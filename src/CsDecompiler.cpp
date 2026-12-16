#include "CsDecompiler.h"

#include <unordered_map>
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
    {
        const size_t n = m_nodes.size();
        if (n > 0) {
            m_visited.resize(n, 0);
            m_usedLabels.resize(n, 0);
            m_bfsMark.resize(n, 0);
            m_bfsQueue.reserve(std::min<size_t>(n, 256));
            precomputeTargets();
        }
    }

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

        if (!m_variables.empty()) {
            // Сортируем переменные один раз в конце для детерминированного вывода
            std::vector<std::pair<std::string_view, std::string_view>> sortedVars;
            sortedVars.reserve(m_variables.size());
            for (const auto& [name, type] : m_variables) {
                if (!m_externalVars.contains(name)) {
                    sortedVars.emplace_back(name, type);
                }
            }

            if (!sortedVars.empty()) {
                std::ranges::sort(sortedVars, {}, &std::pair<std::string_view, std::string_view>::first);
                for (const auto& [name, type] : sortedVars) {
                    std::format_to(std::back_inserter(result), "{} {};\n", type, name);
                }
                result += '\n';
            }
        }

        result += body;
        return result;
    }

private:
    const std::vector<CS_Node>& m_nodes;
    bool m_showDialogPhrases;
    const std::map<int, std::string>& m_sdbDialogStrings;
    const std::set<std::string>& m_externalVars;

    // Храним типы как string_view (литералы "int", "float", "string") без аллокаций
    std::unordered_map<std::string, std::string_view> m_variables;

    // Плоские структуры вместо std::set<int32_t>
    std::vector<int32_t> m_resolvedTargets;
    std::vector<uint8_t> m_visited;
    std::vector<uint8_t> m_usedLabels;

    // Переиспользуемые буферы для BFS без выделения памяти на каждый if/else
    mutable std::vector<uint32_t> m_bfsMark;
    mutable uint32_t m_bfsGen = 0;
    mutable std::vector<int32_t> m_bfsQueue;

    // Буфер для отступов, чтобы не создавать std::string при каждом рекурсивном вызове
    static constexpr std::string_view kSpaces =
        "                                                                "
        "                                                                ";

    static void appendIndent(std::string& out, int indent) {
        size_t count = static_cast<size_t>(indent) * 4;
        while (count > 0) {
            size_t chunk = std::min(count, kSpaces.size());
            out.append(kSpaces.data(), chunk);
            count -= chunk;
        }
    }

    void precomputeTargets() {
        const int32_t n = static_cast<int32_t>(m_nodes.size());
        m_resolvedTargets.resize(n);

        // Временный массив для детекции циклов прыжков за O(1)
        std::vector<uint32_t> seenGen(n, 0);
        uint32_t gen = 0;

        for (int32_t i = 0; i < n; ++i) {
            ++gen;
            int32_t curr = i;
            while (curr >= 0 && curr < n && m_nodes[curr].opcode == kJmp) {
                if (seenGen[curr] == gen) {
                    break;
                }
                seenGen[curr] = gen;
                curr = (m_nodes[curr].c != -1) ? m_nodes[curr].c : m_nodes[curr].d;
            }
            m_resolvedTargets[i] = curr;
        }
    }

    int32_t resolveTarget(int32_t idx) const noexcept {
        if (idx >= 0 && idx < static_cast<int32_t>(m_resolvedTargets.size())) {
            return m_resolvedTargets[idx];
        }
        return idx;
    }

    void registerVariable(const std::string& name, std::string_view type) {
        if (name.empty()) {
            return;
        }
        auto [it, inserted] = m_variables.try_emplace(name, type);
        if (!inserted) {
            if (type == "float" && it->second == "int") {
                it->second = "float";
            } else if (type == "string") {
                it->second = "string";
            }
        }
    }

    static constexpr int getPrecedence(int32_t opcode) noexcept {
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

    void appendDialogComment(int32_t exprIdx, std::string& out) const {
        if (!m_showDialogPhrases || m_sdbDialogStrings.empty()) {
            return;
        }
        if (exprIdx < 0 || exprIdx >= static_cast<int32_t>(m_nodes.size())) {
            return;
        }

        const auto& node = m_nodes[exprIdx];
        if (node.opcode != kFunc) {
            return;
        }

        std::string_view funcName = csFuncToString(node.value);
        if (funcName != "D_Say" && funcName != "D_Answer") {
            return;
        }

        int32_t argIdx = node.args[0];
        if (argIdx >= 0 && argIdx < static_cast<int32_t>(m_nodes.size()) && m_nodes[argIdx].opcode == kNumberLiteral) {
            int phraseId = static_cast<int>(m_nodes[argIdx].value);
            auto it = m_sdbDialogStrings.find(phraseId);
            if (it != m_sdbDialogStrings.cend()) {
                std::format_to(std::back_inserter(out), " // {}", it->second);
            }
        }
    }

    // Пишем выражение напрямую в выходной буфер без создания промежуточных std::string
    void decompileExprTo(int32_t idx, std::string& out, int parentPrec = 0) {
        if (idx < 0 || idx >= static_cast<int32_t>(m_nodes.size())) {
            return;
        }

        const auto& node = m_nodes[idx];

        if (node.opcode >= 0 && node.opcode <= 18) {
            int prec = getPrecedence(node.opcode);
            bool needParens = (prec < parentPrec);
            if (needParens) out += '(';

            decompileExprTo(node.a, out, prec);
            std::format_to(std::back_inserter(out), " {} ", csOpcodeToString(node.opcode));
            decompileExprTo(node.b, out, prec + 1);

            if (needParens) out += ')';
            return;
        }

        if (node.opcode == 19 || node.opcode == 20) {
            std::format_to(std::back_inserter(out), "{}(", csOpcodeToString(node.opcode));
            decompileExprTo(node.a, out, 100);
            out += ')';
            return;
        }

        switch (node.opcode) {
            case kNumberVarName: {
                std::string name = std::format("var_{}", node.value);
                registerVariable(name, "int");
                out += name;
                break;
            }
            case kStringLiteral: {
                char buffer[512];
                buffer[0] = '\0';
                StringUtils::decodeWin1251ToUtf8Buffer(node.text, buffer);
                std::format_to(std::back_inserter(out), "\"{}\"", buffer);
                break;
            }
            case kStringVarName: {
                registerVariable(node.text, "int");
                out += node.text;
                break;
            }
            case kNumberLiteral: {
                std::format_to(std::back_inserter(out), "{}", node.value);
                break;
            }
            case kFunc: {
                std::format_to(std::back_inserter(out), "{}(", csFuncToString(node.value));
                bool first = true;
                for (int32_t argIdx : node.args) {
                    if (argIdx == -1) {
                        break;
                    }
                    if (!first) {
                        out += ", ";
                    }
                    first = false;
                    decompileExprTo(argIdx, out, 0);
                }
                out += ')';
                break;
            }
            default:
                std::format_to(std::back_inserter(out), "/* unknown_op_{} */", node.opcode);
                break;
        }
    }

    // Вспомогательная обёртка только для случаев, когда нужно имя переменной (kAssign)
    std::string decompileExpr(int32_t idx, int parentPrec = 0) {
        std::string res;
        decompileExprTo(idx, res, parentPrec);
        return res;
    }

    bool isConditionalBranch(const CS_Node& node) const noexcept {
        bool canBranch = (node.opcode >= 0 && node.opcode <= 20) || node.opcode == kFunc;
        return canBranch && (node.c != -1 || node.d != -1);
    }

    int32_t getNextInstruction(const CS_Node& node) const noexcept {
        int32_t rawNext = (node.c != -1) ? node.c : node.d;
        return resolveTarget(rawNext);
    }

    // Поиск ближайшей точки слияния веток TRUE и FALSE без аллокаций в куче
    int32_t findMergeNode(int32_t trueBranch, int32_t falseBranch) const {
        if (trueBranch == -1 || falseBranch == -1) return -1;
        if (trueBranch == falseBranch) return trueBranch;

        const int32_t n = static_cast<int32_t>(m_nodes.size());
        // 1. Помечаем все ноды, достижимые из FALSE, поколением falseGen
        const uint32_t falseGen = ++m_bfsGen;
        m_bfsQueue.clear();
        int32_t startFalse = resolveTarget(falseBranch);
        if (startFalse >= 0 && startFalse < n) {
            m_bfsMark[startFalse] = falseGen;
            m_bfsQueue.push_back(startFalse);
        }
        size_t head = 0;
        while (head < m_bfsQueue.size()) {
            int32_t curr = m_bfsQueue[head++];
            const auto& node = m_nodes[curr];
            auto enqueueFalse = [&](int32_t nextRaw) {
                int32_t next = resolveTarget(nextRaw);
                if (next >= 0 && next < n && m_bfsMark[next] != falseGen) {
                    m_bfsMark[next] = falseGen;
                    m_bfsQueue.push_back(next);
                }
            };
            if (isConditionalBranch(node)) {
                enqueueFalse(node.c);
                enqueueFalse(node.d);
            } else if (node.opcode == kAssign || node.opcode == kFunc) {
                enqueueFalse((node.c != -1) ? node.c : node.d);
            }
        }
        // 2. Идём в ширину по TRUE поколением trueGen; первая встреча с falseGen — точка слияния
        const uint32_t trueGen = ++m_bfsGen;
        m_bfsQueue.clear();
        int32_t startTrue = resolveTarget(trueBranch);
        if (startTrue >= 0 && startTrue < n) {
            if (m_bfsMark[startTrue] == falseGen) {
                return startTrue;
            }
            m_bfsMark[startTrue] = trueGen;
            m_bfsQueue.push_back(startTrue);
        }
        head = 0;
        while (head < m_bfsQueue.size()) {
            int32_t curr = m_bfsQueue[head++];
            const auto& node = m_nodes[curr];
            auto enqueueTrue = [&](int32_t nextRaw) -> int32_t {
                int32_t next = resolveTarget(nextRaw);
                if (next >= 0 && next < n) {
                    if (m_bfsMark[next] == falseGen) {
                        return next;
                    }
                    if (m_bfsMark[next] != trueGen) {
                        m_bfsMark[next] = trueGen;
                        m_bfsQueue.push_back(next);
                    }
                }
                return -1;
            };
            if (isConditionalBranch(node)) {
                if (int32_t found = enqueueTrue(node.c); found != -1) return found;
                if (int32_t found = enqueueTrue(node.d); found != -1) return found;
            } else if (node.opcode == kAssign || node.opcode == kFunc) {
                if (int32_t found = enqueueTrue((node.c != -1) ? node.c : node.d); found != -1) return found;
            }
        }
        return -1;
    }
    void decompileBlock(int32_t startIdx, int32_t stopIdx, int indent, std::string& out) {
        int32_t curr = resolveTarget(startIdx);
        const int32_t n = static_cast<int32_t>(m_nodes.size());
        while (curr >= 0 && curr < n && curr != stopIdx) {
            if (m_visited[curr]) {
                m_usedLabels[curr] = 1;
                appendIndent(out, indent);
                std::format_to(std::back_inserter(out), "goto label_{};\n", curr);
                return;
            }
            m_visited[curr] = 1;
            std::format_to(std::back_inserter(out), "/LABEL_{}/", curr);
            const auto& node = m_nodes[curr];
            if (node.opcode == kAssign) {
                std::string lhs = decompileExpr(node.a);
                appendIndent(out, indent);
                out += lhs;
                out += " = ";
                decompileExprTo(node.b, out);
                out += ';';
                if (node.b >= 0 && node.b < n) {
                    const auto& rhsNode = m_nodes[node.b];
                    if (rhsNode.opcode == kStringLiteral) {
                        registerVariable(lhs, "string");
                    } else if (rhsNode.opcode == kNumberLiteral && std::floor(rhsNode.value) != rhsNode.value) {
                        registerVariable(lhs, "float");
                    }
                }
                appendDialogComment(node.b, out);
                out += '\n';
                curr = getNextInstruction(node);
            }
            else if (isConditionalBranch(node)) {
                int32_t trueTarget = resolveTarget(node.c);
                int32_t falseTarget = resolveTarget(node.d);
                int32_t mergeNode = findMergeNode(trueTarget, falseTarget);
                appendIndent(out, indent);
                out += "if (";
                decompileExprTo(curr, out);
                out += ") {";
                appendDialogComment(curr, out);
                out += '\n';
                if (trueTarget != mergeNode && trueTarget != -1) {
                    decompileBlock(trueTarget, mergeNode, indent + 1, out);
                }
                appendIndent(out, indent);
                out += "}\n";
                if (falseTarget != mergeNode && falseTarget != -1) {
                    appendIndent(out, indent);
                    out += "else {\n";
                    decompileBlock(falseTarget, mergeNode, indent + 1, out);
                    appendIndent(out, indent);
                    out += "}\n";
                }
                curr = mergeNode;
            }
            else if (node.opcode == kFunc) {
                registerVariable("dummy_res", "int");
                appendIndent(out, indent);
                out += "dummy_res = ";
                decompileExprTo(curr, out);
                out += ';';
                appendDialogComment(curr, out);
                out += '\n';
                curr = getNextInstruction(node);
            }
            else {
                break;
            }
        }
    }
    void cleanupLabels(std::string& body) const {
        std::string cleaned;
        cleaned.reserve(body.size());
        constexpr std::string_view kPrefix = "/LABEL_";
        constexpr std::string_view kSuffix = "/";
        size_t pos = 0;
        while (pos < body.size()) {
            size_t markerStart = body.find(kPrefix, pos);
            if (markerStart == std::string::npos) {
                cleaned.append(body, pos, std::string::npos);
                break;
            }
            cleaned.append(body, pos, markerStart - pos);
            size_t numStart = markerStart + kPrefix.size();
            size_t markerEnd = body.find(kSuffix, numStart);
            if (markerEnd == std::string::npos) {
                cleaned.append(body, markerStart, std::string::npos);
                break;
            }
            int32_t labelId = 0;
            std::from_chars(body.data() + numStart, body.data() + markerEnd, labelId);
            if (labelId >= 0 && static_cast<size_t>(labelId) < m_usedLabels.size() && m_usedLabels[labelId]) {
                std::format_to(std::back_inserter(cleaned), "label_{}:\n", labelId);
            }
            pos = markerEnd + kSuffix.size();
        }
        body = std::move(cleaned);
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

