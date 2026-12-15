#include "CsDecompiler.h"

#include <format>
#include <cmath>
#include <vector>

#include "enums/CsFunctions.h"
#include "enums/CsOpcodes.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/TracyProfiler.h"

namespace {

class DecompilerContext {
public:
    DecompilerContext(
        const std::vector<CS_Node>& nodes,
        bool showDialogPhrases,
        const std::map<int, std::string>& sdbDialogStrings,
        const std::set<std::string>& externalVars
    )
        : m_nodes(nodes)
        , m_showDialogPhrases(showDialogPhrases)
        , m_sdbDialogStrings(sdbDialogStrings)
        , m_externalVars(externalVars)
    {}

    std::string run() {
        if (m_nodes.empty()) {
            return {};
        }

        std::string body;
        body.reserve(m_nodes.size() * 32);

        decompileBlock(0, -1, 0, body);
        cleanupLabels(body);

        std::string result;
        result.reserve(body.size() + m_variables.size() * 24);

        bool hasLocalVars = false;
        for (const auto& [name, type] : m_variables) {
            if (!m_externalVars.contains(name)) {
                result += std::format("{} {};\n", type, name);
                hasLocalVars = true;
            }
        }

        if (hasLocalVars) {
            result += '\n';
        }

        result += body;
        return result;
    }

private:
    const std::vector<CS_Node>& m_nodes;
    bool m_showDialogPhrases;
    const std::map<int, std::string>& m_sdbDialogStrings;
    const std::set<std::string>& m_externalVars;

    std::map<std::string, std::string> m_variables;
    std::set<int32_t> m_visited;
    std::set<int32_t> m_usedLabels;

    void registerVariable(const std::string& name, std::string_view type) {
        if (name.empty()) {
            return;
        }
        auto it = m_variables.find(name);
        if (it == m_variables.end()) {
            m_variables.emplace(name, type);
        } else if (type == "float" && it->second == "int") {
            it->second = "float";
        } else if (type == "string") {
            it->second = "string";
        }
    }

    int32_t resolveTarget(int32_t idx) const {
        std::set<int32_t> seen;
        while (idx >= 0 && idx < static_cast<int32_t>(m_nodes.size()) && m_nodes[idx].opcode == kJmp) {
            if (!seen.insert(idx).second) {
                break;
            }
            idx = (m_nodes[idx].c != -1) ? m_nodes[idx].c : m_nodes[idx].d;
        }
        return idx;
    }

    static int getPrecedence(int32_t opcode) noexcept {
        switch (opcode) {
            case 0: return 1;  // ||
            case 1: return 2;  // ^^
            case 2: return 3;  // &&
            case 3: return 4;  // |
            case 4: return 5;  // ^
            case 5: return 6;  // &
            case 6: case 7: return 7; // !=, ==
            case 8: case 9: case 10: case 11: return 8; // >=, <=, >, <
            case 12: case 13: return 9; // <<, >>
            case 14: case 15: return 10; // +, -
            case 16: case 17: case 18: return 11; // *, /, %
            default: return 0;
        }
    }

    std::string buildDialogComment(int32_t exprIdx) const {
        if (!m_showDialogPhrases || m_sdbDialogStrings.empty()) {
            return {};
        }
        if (exprIdx < 0 || exprIdx >= static_cast<int32_t>(m_nodes.size())) {
            return {};
        }

        const auto& node = m_nodes[exprIdx];
        if (node.opcode != kFunc) {
            return {};
        }

        std::string_view funcName = csFuncToString(node.value);
        if (funcName != "D_Say" && funcName != "D_Answer") {
            return {};
        }

        int32_t argIdx = node.args[0];
        if (argIdx >= 0 && argIdx < static_cast<int32_t>(m_nodes.size()) && m_nodes[argIdx].opcode == kNumberLiteral) {
            int phraseId = static_cast<int>(m_nodes[argIdx].value);
            auto it = m_sdbDialogStrings.find(phraseId);
            if (it != m_sdbDialogStrings.cend()) {
                return std::format(" // {}", it->second);
            }
        }
        return {};
    }

    std::string decompileExpr(int32_t idx, int parentPrec = 0) {
        if (idx < 0 || idx >= static_cast<int32_t>(m_nodes.size())) {
            return {};
        }

        const auto& node = m_nodes[idx];

        if (node.opcode >= 0 && node.opcode <= 18) {
            int prec = getPrecedence(node.opcode);
            std::string lhs = decompileExpr(node.a, prec);
            std::string rhs = decompileExpr(node.b, prec + 1);
            std::string expr = std::format("{} {} {}", lhs, csOpcodeToString(node.opcode), rhs);
            return (prec < parentPrec) ? std::format("({})", expr) : expr;
        }

        if (node.opcode == 19 || node.opcode == 20) {
            return std::format("{}({})", csOpcodeToString(node.opcode), decompileExpr(node.a, 100));
        }

        switch (node.opcode) {
            case kNumberVarName: {
                std::string name = std::format("var_{}", node.value);
                registerVariable(name, "int");
                return name;
            }
            case kStringLiteral: {
                char buffer[512];
                buffer[0] = '\0';
                StringUtils::decodeWin1251ToUtf8Buffer(node.text, buffer);
                return std::format("\"{}\"", buffer);
            }
            case kStringVarName: {
                registerVariable(node.text, "int");
                return node.text;
            }
            case kNumberLiteral: {
                return std::format("{}", node.value);
            }
            case kFunc: {
                std::string_view funcName = csFuncToString(node.value);
                std::string argsStr;
                for (int32_t argIdx : node.args) {
                    if (argIdx == -1) {
                        break;
                    }
                    if (!argsStr.empty()) {
                        argsStr += ", ";
                    }
                    argsStr += decompileExpr(argIdx, 0);
                }
                return std::format("{}({})", funcName, argsStr);
            }
            default:
                return std::format("/* unknown_op_{} */", node.opcode);
        }
    }

    bool isConditionalBranch(const CS_Node& node) const noexcept {
        bool canBranch = (node.opcode >= 0 && node.opcode <= 20) || node.opcode == kFunc;
        return canBranch && (node.c != -1 || node.d != -1);
    }

    int32_t getNextInstruction(const CS_Node& node) const {
        int32_t rawNext = (node.c != -1) ? node.c : node.d;
        return resolveTarget(rawNext);
    }

    std::vector<int32_t> getReachableChain(int32_t startIdx) const {
        std::vector<int32_t> chain;
        std::set<int32_t> seen;
        int32_t curr = resolveTarget(startIdx);

        while (curr >= 0 && curr < static_cast<int32_t>(m_nodes.size()) && seen.insert(curr).second) {
            chain.push_back(curr);
            const auto& node = m_nodes[curr];
            if (isConditionalBranch(node)) {
                curr = findMergeNode(resolveTarget(node.c), resolveTarget(node.d));
            } else {
                curr = getNextInstruction(node);
            }
        }
        return chain;
    }

    std::set<int32_t> collectReachable(int32_t startIdx) const {
        std::set<int32_t> reachable;
        std::vector<int32_t> queue;

        int32_t start = resolveTarget(startIdx);
        if (start >= 0 && start < static_cast<int32_t>(m_nodes.size())) {
            reachable.insert(start);
            queue.push_back(start);
        }

        size_t head = 0;
        while (head < queue.size()) {
            int32_t curr = queue[head++];
            const auto& node = m_nodes[curr];

            auto enqueue = [&](int32_t nextRaw) {
                int32_t next = resolveTarget(nextRaw);
                if (next >= 0 && next < static_cast<int32_t>(m_nodes.size()) && reachable.insert(next).second) {
                    queue.push_back(next);
                }
            };

            if (isConditionalBranch(node)) {
                enqueue(node.c);
                enqueue(node.d);
            } else if (node.opcode == kAssign || node.opcode == kFunc) {
                enqueue((node.c != -1) ? node.c : node.d);
            }
        }
        return reachable;
    }

    // Поиск ближайшей точки слияния веток TRUE и FALSE
    int32_t findMergeNode(int32_t trueBranch, int32_t falseBranch) const {
        if (trueBranch == -1) return falseBranch;
        if (falseBranch == -1) return trueBranch;
        if (trueBranch == falseBranch) return trueBranch;

        std::set<int32_t> reachableFromFalse = collectReachable(falseBranch);

        // Идём по ветке TRUE в ширину и возвращаем первую ноду, достижимую из FALSE
        std::set<int32_t> visitedTrue;
        std::vector<int32_t> queue;

        int32_t start = resolveTarget(trueBranch);
        if (start >= 0 && start < static_cast<int32_t>(m_nodes.size())) {
            visitedTrue.insert(start);
            queue.push_back(start);
        }

        size_t head = 0;
        while (head < queue.size()) {
            int32_t curr = queue[head++];
            if (reachableFromFalse.contains(curr)) {
                return curr;
            }

            const auto& node = m_nodes[curr];
            auto enqueue = [&](int32_t nextRaw) {
                int32_t next = resolveTarget(nextRaw);
                if (next >= 0 && next < static_cast<int32_t>(m_nodes.size()) && visitedTrue.insert(next).second) {
                    queue.push_back(next);
                }
            };

            if (isConditionalBranch(node)) {
                enqueue(node.c);
                enqueue(node.d);
            } else if (node.opcode == kAssign || node.opcode == kFunc) {
                enqueue((node.c != -1) ? node.c : node.d);
            }
        }

        return -1;
    }

    void decompileBlock(int32_t startIdx, int32_t stopIdx, int indent, std::string& out) {
        int32_t curr = resolveTarget(startIdx);
        std::string pad(static_cast<size_t>(indent) * 4, ' ');

        while (curr >= 0 && curr < static_cast<int32_t>(m_nodes.size()) && curr != stopIdx) {
            if (!m_visited.insert(curr).second) {
                m_usedLabels.insert(curr);
                out += std::format("{}goto label_{};\n", pad, curr);
                return;
            }

            out += std::format("/*LABEL_{}*/", curr);
            const auto& node = m_nodes[curr];

            if (node.opcode == kAssign) {
                std::string lhs = decompileExpr(node.a);
                std::string rhs = decompileExpr(node.b);

                if (node.b >= 0 && node.b < static_cast<int32_t>(m_nodes.size())) {
                    const auto& rhsNode = m_nodes[node.b];
                    if (rhsNode.opcode == kStringLiteral) {
                        registerVariable(lhs, "string");
                    } else if (rhsNode.opcode == kNumberLiteral && std::floor(rhsNode.value) != rhsNode.value) {
                        registerVariable(lhs, "float");
                    }
                }

                std::string comment = buildDialogComment(node.b);
                out += std::format("{}{} = {};{}\n", pad, lhs, rhs, comment);
                curr = getNextInstruction(node);
            }
            else if (isConditionalBranch(node)) {
                std::string cond = decompileExpr(curr);
                std::string comment = buildDialogComment(curr);
                int32_t trueTarget = resolveTarget(node.c);
                int32_t falseTarget = resolveTarget(node.d);
                int32_t mergeNode = findMergeNode(trueTarget, falseTarget);

                out += std::format("{}if ({}) {{{}\n", pad, cond, comment);
                if (trueTarget != mergeNode && trueTarget != -1) {
                    decompileBlock(trueTarget, mergeNode, indent + 1, out);
                }
                out += std::format("{}}}\n", pad);

                if (falseTarget != mergeNode && falseTarget != -1) {
                    out += std::format("{}else {{\n", pad);
                    decompileBlock(falseTarget, mergeNode, indent + 1, out);
                    out += std::format("{}}}\n", pad);
                }

                curr = mergeNode;
            }
            else if (node.opcode == kFunc) {
                registerVariable("dummy_res", "int");
                std::string expr = decompileExpr(curr);
                std::string comment = buildDialogComment(curr);
                out += std::format("{}dummy_res = {};{}\n", pad, expr, comment);
                curr = getNextInstruction(node);
            }
            else {
                break;
            }
        }
    }

    void cleanupLabels(std::string& body) const {
        for (size_t i = 0; i < m_nodes.size(); ++i) {
            std::string marker = std::format("/*LABEL_{}*/", i);
            size_t pos = body.find(marker);
            if (pos != std::string::npos) {
                if (m_usedLabels.contains(static_cast<int32_t>(i))) {
                    body.replace(pos, marker.size(), std::format("label_{}:\n", i));
                } else {
                    body.erase(pos, marker.size());
                }
            }
        }
    }
};

} // namespace

std::string CS_Decompiler::decompile(
    const CS_Data& data,
    bool showDialogPhrases,
    const std::map<int, std::string>& sdbDialogStrings,
    const std::set<std::string>& externalVars)
{
    Tracy_ZoneScoped;

    DecompilerContext ctx(data.nodes, showDialogPhrases, sdbDialogStrings, externalVars);
    return ctx.run();
}

bool CS_Decompiler::decompileToFile(
    std::string_view scrPath,
    const CS_Data& data,
    std::string* error,
    bool showDialogPhrases,
    const std::map<int, std::string>& sdbDialogStrings,
    const std::set<std::string>& externalVars) 
{
    Tracy_ZoneScoped;

    std::string utf8Text = decompile(data, showDialogPhrases, sdbDialogStrings, externalVars);
    std::string win1251Text = StringUtils::decodeUtf8ToWin1251(utf8Text);

    std::span<const uint8_t> bytes(
        reinterpret_cast<const uint8_t*>(win1251Text.data()),
        win1251Text.size()
    );
    return FileUtils::saveFile(scrPath, bytes, error);
}

