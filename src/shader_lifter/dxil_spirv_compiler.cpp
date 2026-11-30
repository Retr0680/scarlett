#include "scarlett/shader_lifter/dxil_spirv_compiler.hpp"
#include "scarlett/shader_lifter/xs2_lifter.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <unordered_map>

#if defined(__linux__)
#include <dlfcn.h>
#include <dxc/dxcapi.h>
#elif defined(_WIN32)
#include <windows.h>
#include <dxcapi.h>
#endif

namespace scarlett::shader_lifter {

namespace {

std::string Trim(std::string_view sv) {
    size_t b = 0;
    while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    size_t e = sv.size();
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
    return std::string(sv.substr(b, e - b));
}

std::vector<std::string> SplitWhitespace(std::string_view sv) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < sv.size()) {
        while (i < sv.size() && std::isspace(static_cast<unsigned char>(sv[i]))) ++i;
        if (i >= sv.size()) break;
        const size_t start = i;
        while (i < sv.size() && !std::isspace(static_cast<unsigned char>(sv[i]))) ++i;
        out.emplace_back(sv.substr(start, i - start));
    }
    return out;
}

std::string SemanticVectorType(const DxilSignatureElement& el) {
    int comps = 0;
    for (char ch : el.mask) {
        if (ch == 'x' || ch == 'y' || ch == 'z' || ch == 'w') ++comps;
    }
    if (comps <= 0 || comps > 4) comps = 4;

    std::string base = "float";
    if (el.format == "uint" || el.format == "u32") base = "uint";
    else if (el.format == "int" || el.format == "i32") base = "int";

    return (comps == 1) ? base : (base + std::to_string(comps));
}

std::string CleanIdentifier(std::string_view sv, const char* fallback) {
    std::string out;
    for (char c : sv) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') {
            out.push_back(c);
        }
    }
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0]))) {
        return fallback;
    }
    return out;
}

std::wstring Utf8ToWide(std::string_view s) {
    std::wstring w;
    w.reserve(s.size());
    for (unsigned char c : s) {
        w.push_back(static_cast<wchar_t>(c));
    }
    return w;
}

std::string StripInlineComment(std::string_view line) {
    const size_t semi = line.find(';');
    return Trim((semi == std::string_view::npos) ? line : line.substr(0, semi));
}

std::vector<std::string> SplitTopLevelArgs(std::string_view s) {
    std::vector<std::string> parts;
    int depth_paren = 0;
    int depth_brace = 0;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '(') ++depth_paren;
        else if (c == ')' && depth_paren > 0) --depth_paren;
        else if (c == '{') ++depth_brace;
        else if (c == '}' && depth_brace > 0) --depth_brace;
        else if (c == ',' && depth_paren == 0 && depth_brace == 0) {
            parts.push_back(Trim(s.substr(start, i - start)));
            start = i + 1;
        }
    }
    if (start < s.size()) {
        parts.push_back(Trim(s.substr(start)));
    }
    return parts;
}

std::string ExtractLastToken(std::string_view arg) {
    const std::string t = Trim(arg);
    if (t.empty()) return {};
    const size_t sp = t.rfind(' ');
    return (sp == std::string::npos) ? t : t.substr(sp + 1);
}

std::string TranslateIrFloatLiteral(std::string_view tok) {
    const std::string s = Trim(tok);
    if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0) {
        uint64_t bits = std::strtoull(s.c_str() + 2, nullptr, 16);
        double d = 0.0;
        std::memcpy(&d, &bits, sizeof(d));
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.9gf", static_cast<float>(d));
        return std::string(buf);
    }
    if (s == "undef" || s == "zeroinitializer") return "0.0f";
    // Append f suffix if plain numeric scientific/float
    if (!s.empty() && (std::isdigit(static_cast<unsigned char>(s[0])) || s[0] == '-')) {
        if (s.find('.') != std::string::npos || s.find('e') != std::string::npos || s.find('E') != std::string::npos) {
            return s + "f";
        }
    }
    return s;
}

std::string ResolveIrOperand(
    std::string_view arg_or_tok,
    const std::unordered_map<std::string, std::string>& ssa_map,
    bool is_float) {
    std::string tok = ExtractLastToken(arg_or_tok);
    if (auto it = ssa_map.find(tok); it != ssa_map.end()) {
        return it->second;
    }
    if (tok == "undef" || tok == "zeroinitializer") {
        return is_float ? "0.0f" : "0u";
    }
    if (is_float) {
        return TranslateIrFloatLiteral(tok);
    }
    if (!tok.empty() && tok[0] == '-') {
        return "uint(" + tok + ")";
    }
    if (!tok.empty() && std::isdigit(static_cast<unsigned char>(tok[0]))) {
        return tok + "u";
    }
    return "0u";
}

struct IrHandleInfo {
    int res_class = 0; // 0=SRV, 1=UAV, 2=CBV, 3=Sampler
    int range_id  = 0;
};

struct IrAggregateRef {
    enum class Kind { CBuf, RawBuf, SampledTex } kind = Kind::CBuf;
    int handle_range = 0;
    std::string index_expr = "0u";
    bool is_float = true;
};

std::string ComponentChar(int idx) {
    switch (idx) {
        case 0: return "x";
        case 1: return "y";
        case 2: return "z";
        case 3: return "w";
        default: return "x";
    }
}

void ParseDisassemblyMetadata(const std::string& disasm, DxilContainerInfo& info) {
    std::istringstream iss(disasm);
    std::string line;

    enum class Section { None, InSig, OutSig, ResBind };
    Section sec = Section::None;

    while (std::getline(iss, line)) {
        if (line.find("; Input signature:") != std::string::npos) {
            sec = Section::InSig;
            continue;
        }
        if (line.find("; Output signature:") != std::string::npos) {
            sec = Section::OutSig;
            continue;
        }
        if (line.find("; Resource Bindings:") != std::string::npos) {
            sec = Section::ResBind;
            continue;
        }
        if (line.find("; Buffer Definitions:") != std::string::npos ||
            line.find("; ViewId state:") != std::string::npos ||
            line.rfind("target ", 0) == 0) {
            sec = Section::None;
        }

        if (line.find("; Vertex Shader") != std::string::npos) {
            info.stage = DxilShaderStage::Vertex;
        } else if (line.find("; Pixel Shader") != std::string::npos) {
            info.stage = DxilShaderStage::Pixel;
        } else if (line.find("; Compute Shader") != std::string::npos) {
            info.stage = DxilShaderStage::Compute;
        }

        if (const size_t ep = line.find("; EntryFunctionName:"); ep != std::string::npos) {
            info.entry_point = CleanIdentifier(Trim(line.substr(ep + 20)), "main");
        }

        if (line.find("!dx.shaderModel") != std::string::npos && info.stage == DxilShaderStage::Unknown) {
            // handled via metadata lines below if needed
        }
        if (line.find("!{!\"vs\"") != std::string::npos) info.stage = DxilShaderStage::Vertex;
        if (line.find("!{!\"ps\"") != std::string::npos) info.stage = DxilShaderStage::Pixel;
        if (line.find("!{!\"cs\"") != std::string::npos) info.stage = DxilShaderStage::Compute;

        // Parse NumThreads metadata: e.g. !9 = !{i32 1, i32 1, i32 1} referenced by entryPoints tag 4
        if (line.rfind("!", 0) == 0 && line.find("= !{i32 ") != std::string::npos) {
            // Check 3-int tuple without string quotes (threadgroup dims)
            if (line.find('\"') == std::string::npos && line.find("i64") == std::string::npos &&
                line.find("null") == std::string::npos) {
                uint32_t x = 0, y = 0, z = 0;
                const size_t brace = line.find("!{");
                if (brace != std::string::npos &&
                    std::sscanf(line.c_str() + brace, "!{i32 %u, i32 %u, i32 %u}", &x, &y, &z) == 3 &&
                    x > 0 && y > 0 && z > 0) {
                    info.threadgroup_x = x;
                    info.threadgroup_y = y;
                    info.threadgroup_z = z;
                }
            }
        }

        // Signature / Resource table rows start with "; " followed by non-header text
        if ((sec == Section::InSig || sec == Section::OutSig) && line.rfind("; ", 0) == 0) {
            const std::string body = Trim(line.substr(2));
            if (body.empty() || body[0] == '-' || body.rfind("Name ", 0) == 0 || body == "no parameters") {
                continue;
            }
            const auto cols = SplitWhitespace(body);
            // Full layout table has 7 columns: Name Index Mask Register SysValue Format Used
            if (cols.size() >= 6 && std::isdigit(static_cast<unsigned char>(cols[1][0]))) {
                DxilSignatureElement el{};
                el.semantic  = cols[0];
                el.index     = static_cast<uint32_t>(std::strtoul(cols[1].c_str(), nullptr, 10));
                el.mask      = cols[2];
                el.sys_value = cols[4];
                el.format    = cols[5];
                if (sec == Section::InSig) {
                    info.input_signature.push_back(std::move(el));
                } else {
                    info.output_signature.push_back(std::move(el));
                }
            }
        } else if (sec == Section::ResBind && line.rfind("; ", 0) == 0) {
            const std::string body = Trim(line.substr(2));
            if (body.empty() || body[0] == '-' || body.rfind("Name ", 0) == 0) {
                continue;
            }
            const auto cols = SplitWhitespace(body);
            if (cols.size() >= 6) {
                if (cols[1] == "cbuffer") ++info.cbuffer_count;
                else if (cols[1] == "UAV") ++info.uav_count;
                else if (cols[1] == "texture") {
                    ++info.texture2d_count;
                } else if (cols[1] == "byte" || cols[1] == "SRV") {
                    ++info.srv_count;
                } else if (cols[1] == "sampler") ++info.sampler_count;
            }
        }
    }

    if (info.entry_point.empty()) {
        // Fallback: parse `define void @EntryName()`
        const size_t def_pos = disasm.find("define void @");
        if (def_pos != std::string::npos) {
            const size_t start = def_pos + 13;
            const size_t paren = disasm.find('(', start);
            if (paren != std::string::npos && paren > start) {
                info.entry_point = CleanIdentifier(disasm.substr(start, paren - start), "main");
            }
        }
    }
    if (info.entry_point.empty()) {
        info.entry_point = "main";
    }
}

std::string TranslateDxilToHlsl(const DxilContainerInfo& info) {
    const std::string entry = info.entry_point.empty() ? "main" : info.entry_point;

    std::unordered_map<std::string, IrHandleInfo>   handles;
    std::unordered_map<std::string, IrAggregateRef> agg_refs;
    std::unordered_map<std::string, std::string>    ssa;
    std::vector<std::string> body_stmts;
    uint32_t tex_sample_counter = 0;

    // Walk lines inside `define void @...()`
    std::istringstream iss(info.disassembly);
    std::string raw_line;
    bool in_func = false;
    while (std::getline(iss, raw_line)) {
        if (!in_func) {
            if (raw_line.rfind("define ", 0) == 0 && raw_line.find('@') != std::string::npos) {
                in_func = true;
            }
            continue;
        }
        if (raw_line == "}") break;

        const std::string line = StripInlineComment(raw_line);
        if (line.empty() || line == "ret void") continue;

        std::string lhs;
        std::string rhs = line;
        if (line[0] == '%') {
            const size_t eq = line.find(" = ");
            if (eq != std::string::npos) {
                lhs = Trim(line.substr(0, eq));
                rhs = Trim(line.substr(eq + 3));
            }
        }

        if (rhs.rfind("call ", 0) == 0) {
            const size_t at = rhs.find('@');
            const size_t lp = (at != std::string::npos) ? rhs.find('(', at) : std::string::npos;
            const size_t rp = (lp != std::string::npos) ? rhs.rfind(')') : std::string::npos;
            if (at != std::string::npos && lp != std::string::npos && rp != std::string::npos) {
                const std::string fn = rhs.substr(at + 1, lp - at - 1);
                const auto args = SplitTopLevelArgs(rhs.substr(lp + 1, rp - lp - 1));

                if (fn == "dx.op.createHandle" && args.size() >= 4 && !lhs.empty()) {
                    handles[lhs] = IrHandleInfo{
                        .res_class = std::atoi(ExtractLastToken(args[1]).c_str()),
                        .range_id  = std::atoi(ExtractLastToken(args[2]).c_str())
                    };
                } else if (fn == "dx.op.createHandleFromBinding" && args.size() >= 3 && !lhs.empty()) {
                    int rclass = 0;
                    // Look for final `i8 <class>` inside `{ i32 .., i32 .., i32 .., i8 <class> }`
                    const size_t rb = args[1].rfind('}');
                    if (rb != std::string::npos) {
                        const size_t sp = args[1].rfind(' ', rb - 1);
                        if (sp != std::string::npos) {
                            rclass = std::atoi(args[1].substr(sp + 1, rb - sp - 1).c_str());
                        }
                    }
                    handles[lhs] = IrHandleInfo{ .res_class = rclass, .range_id = 0 };
                } else if (fn.rfind("dx.op.loadInput.", 0) == 0 && args.size() >= 4 && !lhs.empty()) {
                    const int sig_id = std::atoi(ExtractLastToken(args[1]).c_str());
                    const int col    = std::atoi(ExtractLastToken(args[3]).c_str());
                    if (sig_id >= 0 && static_cast<size_t>(sig_id) < info.input_signature.size()) {
                        ssa[lhs] = "vin.in_" + std::to_string(sig_id) + "." + ComponentChar(col);
                    } else {
                        ssa[lhs] = "0.0f";
                    }
                } else if (fn.rfind("dx.op.storeOutput.", 0) == 0 && args.size() >= 5) {
                    const int sig_id = std::atoi(ExtractLastToken(args[1]).c_str());
                    const int col    = std::atoi(ExtractLastToken(args[3]).c_str());
                    const bool is_flt = (fn.find(".f32") != std::string::npos);
                    const std::string val = ResolveIrOperand(args[4], ssa, is_flt);
                    if (sig_id >= 0 && static_cast<size_t>(sig_id) < info.output_signature.size()) {
                        body_stmts.push_back(
                            "    vout.out_" + std::to_string(sig_id) + "." + ComponentChar(col) + " = " + val + ";");
                    }
                } else if (fn == "dx.op.threadId.i32" && args.size() >= 2 && !lhs.empty()) {
                    const int comp = std::atoi(ExtractLastToken(args[1]).c_str());
                    ssa[lhs] = "tid." + ComponentChar(comp);
                } else if (fn == "dx.op.threadIdInGroup.i32" && args.size() >= 2 && !lhs.empty()) {
                    const int comp = std::atoi(ExtractLastToken(args[1]).c_str());
                    ssa[lhs] = "gtid." + ComponentChar(comp);
                } else if (fn == "dx.op.groupId.i32" && args.size() >= 2 && !lhs.empty()) {
                    const int comp = std::atoi(ExtractLastToken(args[1]).c_str());
                    ssa[lhs] = "gid." + ComponentChar(comp);
                } else if (fn == "dx.op.flattenedThreadIdInGroup.i32" && !lhs.empty()) {
                    ssa[lhs] = "gidx";
                } else if (fn.rfind("dx.op.cbufferLoadLegacy.", 0) == 0 && args.size() >= 3 && !lhs.empty()) {
                    const std::string hname = ExtractLastToken(args[1]);
                    const std::string reg   = ResolveIrOperand(args[2], ssa, false);
                    const int range = handles.contains(hname) ? handles[hname].range_id : 0;
                    agg_refs[lhs] = IrAggregateRef{
                        .kind = IrAggregateRef::Kind::CBuf,
                        .handle_range = range,
                        .index_expr = reg,
                        .is_float = (fn.find(".f32") != std::string::npos)
                    };
                } else if ((fn.rfind("dx.op.bufferLoad.", 0) == 0 || fn.rfind("dx.op.rawBufferLoad.", 0) == 0) &&
                           args.size() >= 3 && !lhs.empty()) {
                    const std::string hname = ExtractLastToken(args[1]);
                    const std::string addr  = ResolveIrOperand(args[2], ssa, false);
                    const auto hi = handles.contains(hname) ? handles[hname] : IrHandleInfo{};
                    agg_refs[lhs] = IrAggregateRef{
                        .kind = IrAggregateRef::Kind::RawBuf,
                        .handle_range = (hi.res_class == 1) ? 1 : 0, // 1 = UAV (u0), 0 = SRV (t0)
                        .index_expr = addr,
                        .is_float = (fn.find(".f32") != std::string::npos)
                    };
                } else if ((fn.rfind("dx.op.sample.", 0) == 0 || fn.rfind("dx.op.sampleLevel.", 0) == 0) &&
                           args.size() >= 5 && !lhs.empty()) {
                    const std::string u_expr = ResolveIrOperand(args[3], ssa, true);
                    const std::string v_expr = ResolveIrOperand(args[4], ssa, true);
                    const std::string var_name = "tex_sample_" + std::to_string(tex_sample_counter++);
                    if (fn.rfind("dx.op.sampleLevel.", 0) == 0 && args.size() >= 8) {
                        const std::string lod_expr = ResolveIrOperand(args[7], ssa, true);
                        body_stmts.push_back(
                            "    float4 " + var_name + " = tex0.SampleLevel(samp0, float2(" +
                            u_expr + ", " + v_expr + "), " + lod_expr + ");");
                    } else if (info.stage == DxilShaderStage::Compute) {
                        body_stmts.push_back(
                            "    float4 " + var_name + " = tex0.SampleLevel(samp0, float2(" +
                            u_expr + ", " + v_expr + "), 0.0f);");
                    } else {
                        body_stmts.push_back(
                            "    float4 " + var_name + " = tex0.Sample(samp0, float2(" +
                            u_expr + ", " + v_expr + "));");
                    }
                    agg_refs[lhs] = IrAggregateRef{
                        .kind = IrAggregateRef::Kind::SampledTex,
                        .handle_range = 0,
                        .index_expr = var_name,
                        .is_float = true
                    };
                } else if ((fn.rfind("dx.op.bufferStore.", 0) == 0 || fn.rfind("dx.op.rawBufferStore.", 0) == 0) &&
                           args.size() >= 9) {
                    const bool is_flt = (fn.find(".f32") != std::string::npos);
                    const std::string addr = ResolveIrOperand(args[2], ssa, false);
                    const int mask = std::atoi(ExtractLastToken(args[8]).c_str());
                    const std::string v0 = ResolveIrOperand(args[4], ssa, is_flt);
                    const std::string v1 = ResolveIrOperand(args[5], ssa, is_flt);
                    const std::string v2 = ResolveIrOperand(args[6], ssa, is_flt);
                    const std::string v3 = ResolveIrOperand(args[7], ssa, is_flt);
                    auto wrap_uint = [&](const std::string& e) { return is_flt ? ("asuint(" + e + ")") : e; };
                    if (mask == 15) {
                        body_stmts.push_back(
                            "    uav0.Store4(" + addr + ", uint4(" + wrap_uint(v0) + ", " + wrap_uint(v1) +
                            ", " + wrap_uint(v2) + ", " + wrap_uint(v3) + "));");
                    } else {
                        if (mask & 1) body_stmts.push_back("    uav0.Store(" + addr + ", " + wrap_uint(v0) + ");");
                        if (mask & 2) body_stmts.push_back("    uav0.Store((" + addr + ") + 4u, " + wrap_uint(v1) + ");");
                        if (mask & 4) body_stmts.push_back("    uav0.Store((" + addr + ") + 8u, " + wrap_uint(v2) + ");");
                        if (mask & 8) body_stmts.push_back("    uav0.Store((" + addr + ") + 12u, " + wrap_uint(v3) + ");");
                    }
                }
            }
            continue;
        }

        if (!lhs.empty() && rhs.rfind("extractvalue ", 0) == 0) {
            const size_t last_comma = rhs.rfind(',');
            if (last_comma != std::string::npos) {
                const std::string agg_part = Trim(rhs.substr(0, last_comma));
                const std::string agg_tok  = ExtractLastToken(agg_part);
                const int comp = std::atoi(Trim(rhs.substr(last_comma + 1)).c_str());
                if (auto it = agg_refs.find(agg_tok); it != agg_refs.end()) {
                    if (it->second.kind == IrAggregateRef::Kind::CBuf) {
                        const std::string access = "cb0_data[" + it->second.index_expr + "]." + ComponentChar(comp);
                        ssa[lhs] = it->second.is_float ? access : ("asuint(" + access + ")");
                    } else if (it->second.kind == IrAggregateRef::Kind::SampledTex) {
                        ssa[lhs] = it->second.index_expr + "." + ComponentChar(comp);
                    } else {
                        const char* buf_name = (it->second.handle_range == 1) ? "uav0" : "srv0";
                        const std::string offset = "((" + it->second.index_expr + ") + " + std::to_string(comp * 4) + "u)";
                        const std::string ld = std::string(buf_name) + ".Load(" + offset + ")";
                        ssa[lhs] = it->second.is_float ? ("asfloat(" + ld + ")") : ld;
                    }
                }
            }
            continue;
        }

        // Binary arithmetic/bitwise operations
        struct BinOp { const char* ir; const char* hlsl; bool is_float; };
        static constexpr BinOp kBinOps[] = {
            {"fadd ", "+", true}, {"fsub ", "-", true}, {"fmul ", "*", true}, {"fdiv ", "/", true},
            {"add ",  "+", false},{"sub ",  "-", false},{"mul ",  "*", false},
            {"xor ",  "^", false},{"or ",   "|", false},{"and ",  "&", false},
            {"shl ",  "<<",false},{"lshr ", ">>",false}
        };
        if (!lhs.empty()) {
            bool matched = false;
            for (const auto& bo : kBinOps) {
                if (rhs.rfind(bo.ir, 0) == 0) {
                    const size_t comma = rhs.find(',');
                    if (comma != std::string::npos) {
                        const std::string a = ResolveIrOperand(rhs.substr(0, comma), ssa, bo.is_float);
                        const std::string b = ResolveIrOperand(rhs.substr(comma + 1), ssa, bo.is_float);
                        ssa[lhs] = "(" + a + " " + bo.hlsl + " " + b + ")";
                    }
                    matched = true;
                    break;
                }
            }
            if (matched) continue;

            if (rhs.rfind("uitofp ", 0) == 0 || rhs.rfind("sitofp ", 0) == 0) {
                const size_t to_pos = rhs.find(" to ");
                if (to_pos != std::string::npos) {
                    ssa[lhs] = "float(" + ResolveIrOperand(rhs.substr(0, to_pos), ssa, false) + ")";
                }
            } else if (rhs.rfind("fptoui ", 0) == 0 || rhs.rfind("fptosi ", 0) == 0) {
                const size_t to_pos = rhs.find(" to ");
                if (to_pos != std::string::npos) {
                    ssa[lhs] = "uint(" + ResolveIrOperand(rhs.substr(0, to_pos), ssa, true) + ")";
                }
            } else if (rhs.rfind("bitcast ", 0) == 0) {
                const size_t to_pos = rhs.find(" to ");
                if (to_pos != std::string::npos) {
                    const bool dst_flt = (rhs.find("float", to_pos) != std::string::npos);
                    ssa[lhs] = dst_flt
                        ? ("asfloat(" + ResolveIrOperand(rhs.substr(0, to_pos), ssa, false) + ")")
                        : ("asuint(" + ResolveIrOperand(rhs.substr(0, to_pos), ssa, true) + ")");
                }
            }
        }
    }

    std::ostringstream hlsl;
    if (info.cbuffer_count > 0 || info.stage != DxilShaderStage::Unknown) {
        hlsl << "[[vk::binding(2, 0)]] cbuffer GuestCB0 : register(b0) { float4 cb0_data[16]; };\n";
    }
    if (info.stage == DxilShaderStage::Compute || info.uav_count > 0) {
        hlsl << "[[vk::binding(1, 0)]] RWByteAddressBuffer uav0 : register(u0);\n";
    }
    if (info.srv_count > 0) {
        hlsl << "[[vk::binding(3, 0)]] ByteAddressBuffer srv0 : register(t0);\n";
    }
    if (info.texture2d_count > 0) {
        hlsl << "[[vk::binding(4, 0)]] Texture2D<float4> tex0 : register(t0);\n";
    }
    if (info.sampler_count > 0 || info.texture2d_count > 0) {
        hlsl << "[[vk::binding(5, 0)]] SamplerState samp0 : register(s0);\n";
    }
    hlsl << "\n";

    if (info.stage == DxilShaderStage::Compute) {
        hlsl << "[numthreads(" << info.threadgroup_x << ", " << info.threadgroup_y << ", " << info.threadgroup_z << ")]\n";
        hlsl << "void " << entry << "(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID, uint gidx : SV_GroupIndex) {\n";
        for (const auto& st : body_stmts) {
            hlsl << st << "\n";
        }
        hlsl << "}\n";
    } else if (info.stage == DxilShaderStage::Vertex) {
        if (!info.input_signature.empty()) {
            hlsl << "struct VSIn {\n";
            uint32_t loc = 0;
            for (size_t i = 0; i < info.input_signature.size(); ++i) {
                const auto& el = info.input_signature[i];
                hlsl << "    ";
                if (el.sys_value == "NONE") {
                    hlsl << "[[vk::location(" << loc++ << ")]] ";
                }
                hlsl << SemanticVectorType(el) << " in_" << i << " : " << el.semantic;
                if (el.index > 0 || el.semantic == "COLOR" || el.semantic == "TEXCOORD") {
                    hlsl << el.index;
                }
                hlsl << ";\n";
            }
            hlsl << "};\n\n";
        }
        hlsl << "struct VSOut {\n";
        if (info.output_signature.empty()) {
            hlsl << "    float4 pos : SV_Position;\n";
        } else {
            uint32_t loc = 0;
            for (size_t i = 0; i < info.output_signature.size(); ++i) {
                const auto& el = info.output_signature[i];
                hlsl << "    ";
                if (el.sys_value != "POS" && el.semantic != "SV_Position") {
                    hlsl << "[[vk::location(" << loc++ << ")]] ";
                }
                hlsl << SemanticVectorType(el) << " out_" << i << " : " << el.semantic;
                if (el.semantic != "SV_Position" && (el.index > 0 || el.semantic == "COLOR" || el.semantic == "TEXCOORD")) {
                    hlsl << el.index;
                }
                hlsl << ";\n";
            }
        }
        hlsl << "};\n\n";
        hlsl << "VSOut " << entry << "(" << (info.input_signature.empty() ? "" : "VSIn vin") << ") {\n";
        hlsl << "    VSOut vout = (VSOut)0;\n";
        for (const auto& st : body_stmts) {
            hlsl << st << "\n";
        }
        hlsl << "    return vout;\n";
        hlsl << "}\n";
    } else if (info.stage == DxilShaderStage::Pixel) {
        if (!info.input_signature.empty()) {
            hlsl << "struct PSIn {\n";
            uint32_t loc = 0;
            for (size_t i = 0; i < info.input_signature.size(); ++i) {
                const auto& el = info.input_signature[i];
                hlsl << "    ";
                if (el.sys_value != "POS" && el.semantic != "SV_Position") {
                    hlsl << "[[vk::location(" << loc++ << ")]] ";
                }
                hlsl << SemanticVectorType(el) << " in_" << i << " : " << el.semantic;
                if (el.semantic != "SV_Position" && (el.index > 0 || el.semantic == "COLOR" || el.semantic == "TEXCOORD")) {
                    hlsl << el.index;
                }
                hlsl << ";\n";
            }
            hlsl << "};\n\n";
        }
        hlsl << "struct PSOut {\n";
        if (info.output_signature.empty()) {
            hlsl << "    float4 out_0 : SV_Target0;\n";
        } else {
            for (size_t i = 0; i < info.output_signature.size(); ++i) {
                const auto& el = info.output_signature[i];
                hlsl << "    " << SemanticVectorType(el) << " out_" << i << " : " << el.semantic << el.index << ";\n";
            }
        }
        hlsl << "};\n\n";
        hlsl << "PSOut " << entry << "(" << (info.input_signature.empty() ? "" : "PSIn vin") << ") {\n";
        hlsl << "    PSOut vout = (PSOut)0;\n";
        for (const auto& st : body_stmts) {
            hlsl << st << "\n";
        }
        hlsl << "    return vout;\n";
        hlsl << "}\n";
    }

    return hlsl.str();
}

} // namespace

DxilSpirvCompiler::DxilSpirvCompiler() {
#if defined(__linux__)
    lib_handle_ = dlopen("libdxcompiler.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib_handle_) {
        lib_handle_ = dlopen("/usr/lib/libdxcompiler.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (lib_handle_) {
        dxc_create_fn_ = dlsym(lib_handle_, "DxcCreateInstance");
    }
#elif defined(_WIN32)
    HMODULE mod = LoadLibraryA("dxcompiler.dll");
    if (mod) {
        lib_handle_    = static_cast<void*>(mod);
        dxc_create_fn_ = reinterpret_cast<void*>(GetProcAddress(mod, "DxcCreateInstance"));
    }
#endif
    if (dxc_create_fn_) {
        std::fprintf(stdout, "[DXC_SPIRV] Loaded DirectX Shader Compiler (SM 6.6 -> Vulkan 1.3 SPIR-V).\n");
    } else {
        std::fprintf(stderr, "[DXC_SPIRV] Warning: libdxcompiler not found; SPIR-V backend unavailable.\n");
    }
}

DxilSpirvCompiler::~DxilSpirvCompiler() {
#if defined(__linux__)
    if (lib_handle_) dlclose(lib_handle_);
#elif defined(_WIN32)
    if (lib_handle_) FreeLibrary(static_cast<HMODULE>(lib_handle_));
#endif
}

SpirvCompileResult DxilSpirvCompiler::CompileHlslToSpirv(
    const std::string& hlsl_source,
    const std::wstring& entry_point,
    const std::wstring& target_profile) const {
    SpirvCompileResult out{};
    if (!dxc_create_fn_) {
        out.diagnostics = "libdxcompiler not loaded";
        return out;
    }

    auto create_instance = reinterpret_cast<DxcCreateInstanceProc>(dxc_create_fn_);

    IDxcUtils* utils = nullptr;
    if (FAILED(create_instance(CLSID_DxcUtils, __uuidof(IDxcUtils), reinterpret_cast<void**>(&utils))) || !utils) {
        out.diagnostics = "DxcCreateInstance(CLSID_DxcUtils) failed";
        return out;
    }

    IDxcCompiler3* compiler = nullptr;
    if (FAILED(create_instance(CLSID_DxcCompiler, __uuidof(IDxcCompiler3), reinterpret_cast<void**>(&compiler))) || !compiler) {
        utils->Release();
        out.diagnostics = "DxcCreateInstance(CLSID_DxcCompiler) failed";
        return out;
    }

    IDxcIncludeHandler* include_handler = nullptr;
    utils->CreateDefaultIncludeHandler(&include_handler);

    DxcBuffer src_buf{};
    src_buf.Ptr      = hlsl_source.data();
    src_buf.Size     = hlsl_source.size();
    src_buf.Encoding = DXC_CP_UTF8;

    LPCWSTR args[] = {
        L"-spirv",
        L"-fvk-bind-resource-heap", L"0", L"1",
        L"-fvk-bind-sampler-heap", L"0", L"2",
        L"-T",
        target_profile.c_str(),
        L"-E",
        entry_point.c_str(),
        L"-fvk-use-dx-layout",
        L"-fspv-target-env=vulkan1.3",
        L"-O3"
    };

    IDxcResult* result = nullptr;
    HRESULT hr = compiler->Compile(
        &src_buf,
        args,
        static_cast<uint32_t>(sizeof(args) / sizeof(args[0])),
        include_handler,
        __uuidof(IDxcResult),
        reinterpret_cast<void**>(&result));

    if (include_handler) include_handler->Release();

    if (FAILED(hr) || !result) {
        compiler->Release();
        utils->Release();
        out.diagnostics = "IDxcCompiler3::Compile invocation failed";
        return out;
    }

    IDxcBlobUtf8* errors = nullptr;
    if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, __uuidof(IDxcBlobUtf8), reinterpret_cast<void**>(&errors), nullptr)) && errors) {
        if (errors->GetStringLength() > 0 && errors->GetStringPointer()) {
            out.diagnostics.assign(errors->GetStringPointer(), errors->GetStringLength());
        }
        errors->Release();
    }

    HRESULT compile_status = E_FAIL;
    result->GetStatus(&compile_status);

    if (SUCCEEDED(compile_status)) {
        IDxcBlob* spv_blob = nullptr;
        if (SUCCEEDED(result->GetOutput(DXC_OUT_OBJECT, __uuidof(IDxcBlob), reinterpret_cast<void**>(&spv_blob), nullptr)) && spv_blob) {
            const size_t byte_size = spv_blob->GetBufferSize();
            if (byte_size >= 4 && (byte_size % 4 == 0)) {
                out.spirv_words.resize(byte_size / 4);
                std::memcpy(out.spirv_words.data(), spv_blob->GetBufferPointer(), byte_size);
                out.success = (out.spirv_words[0] == 0x07230203u);
                for (wchar_t ch : entry_point) {
                    out.entry_point.push_back(static_cast<char>(ch));
                }
            }
            spv_blob->Release();
        }
    }

    result->Release();
    compiler->Release();
    utils->Release();
    return out;
}

DxilBinaryCompileResult DxilSpirvCompiler::CompileHlslToDxil(
    const std::string& hlsl_source,
    const std::wstring& entry_point,
    const std::wstring& target_profile) const {
    DxilBinaryCompileResult out{};
    if (!dxc_create_fn_) {
        out.diagnostics = "libdxcompiler not loaded";
        return out;
    }

    auto create_instance = reinterpret_cast<DxcCreateInstanceProc>(dxc_create_fn_);

    IDxcUtils* utils = nullptr;
    if (FAILED(create_instance(CLSID_DxcUtils, __uuidof(IDxcUtils), reinterpret_cast<void**>(&utils))) || !utils) {
        out.diagnostics = "DxcCreateInstance(CLSID_DxcUtils) failed";
        return out;
    }

    IDxcCompiler3* compiler = nullptr;
    if (FAILED(create_instance(CLSID_DxcCompiler, __uuidof(IDxcCompiler3), reinterpret_cast<void**>(&compiler))) || !compiler) {
        utils->Release();
        out.diagnostics = "DxcCreateInstance(CLSID_DxcCompiler) failed";
        return out;
    }

    IDxcIncludeHandler* include_handler = nullptr;
    utils->CreateDefaultIncludeHandler(&include_handler);

    DxcBuffer src_buf{};
    src_buf.Ptr      = hlsl_source.data();
    src_buf.Size     = hlsl_source.size();
    src_buf.Encoding = DXC_CP_UTF8;

    LPCWSTR args[] = {
        L"-T", target_profile.c_str(),
        L"-E", entry_point.c_str(),
        L"-O3"
    };

    IDxcResult* result = nullptr;
    HRESULT hr = compiler->Compile(
        &src_buf,
        args,
        static_cast<uint32_t>(sizeof(args) / sizeof(args[0])),
        include_handler,
        __uuidof(IDxcResult),
        reinterpret_cast<void**>(&result));

    if (include_handler) include_handler->Release();

    if (FAILED(hr) || !result) {
        compiler->Release();
        utils->Release();
        out.diagnostics = "IDxcCompiler3::Compile (DXIL) failed";
        return out;
    }

    IDxcBlobUtf8* errors = nullptr;
    if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, __uuidof(IDxcBlobUtf8), reinterpret_cast<void**>(&errors), nullptr)) && errors) {
        if (errors->GetStringLength() > 0 && errors->GetStringPointer()) {
            out.diagnostics.assign(errors->GetStringPointer(), errors->GetStringLength());
        }
        errors->Release();
    }

    HRESULT compile_status = E_FAIL;
    result->GetStatus(&compile_status);
    if (SUCCEEDED(compile_status)) {
        IDxcBlob* dxil_blob = nullptr;
        if (SUCCEEDED(result->GetOutput(DXC_OUT_OBJECT, __uuidof(IDxcBlob), reinterpret_cast<void**>(&dxil_blob), nullptr)) && dxil_blob) {
            const size_t sz = dxil_blob->GetBufferSize();
            if (sz >= sizeof(DxbcContainerHeader)) {
                out.container_bytes.resize(sz);
                std::memcpy(out.container_bytes.data(), dxil_blob->GetBufferPointer(), sz);
                out.success = true;
            }
            dxil_blob->Release();
        }
    }

    result->Release();
    compiler->Release();
    utils->Release();
    return out;
}

DxilContainerInfo DxilSpirvCompiler::InspectDxbcContainer(
    const void* container_data,
    size_t container_bytes) const {
    DxilContainerInfo info{};
    if (!container_data || container_bytes < sizeof(DxbcContainerHeader)) {
        info.diagnostics = "Container too small";
        return info;
    }

    const auto* bytes = static_cast<const uint8_t*>(container_data);
    DxbcContainerHeader hdr{};
    std::memcpy(&hdr, bytes, sizeof(hdr));
    constexpr uint32_t kFourCcDxbc = 0x43425844U; // 'DXBC'
    constexpr uint32_t kFourCcXbc0 = 0x30434258U; // 'XBC0'
    if (hdr.fourcc != kFourCcDxbc && hdr.fourcc != kFourCcXbc0) {
        info.diagnostics = "Not a DXBC/XBC0 container";
        return info;
    }

    if (sizeof(DxbcContainerHeader) + static_cast<size_t>(hdr.chunk_count) * sizeof(uint32_t) > container_bytes) {
        info.diagnostics = "Corrupt DXBC chunk offset table";
        return info;
    }

    // Scan container chunks first for optional XS2/XSHD RDNA2 payload
    constexpr uint32_t kFourCcXs2  = 0x20325358U; // 'XS2 '
    constexpr uint32_t kFourCcXshd = 0x44485358U; // 'XSHD'
    for (uint32_t c = 0; c < hdr.chunk_count; ++c) {
        uint32_t off = 0;
        std::memcpy(&off, bytes + sizeof(DxbcContainerHeader) + c * sizeof(uint32_t), sizeof(off));
        if (static_cast<size_t>(off) + 8 > container_bytes) {
            info.diagnostics = "Corrupt DXBC chunk offset";
            return info;
        }
        uint32_t chunk_fourcc = 0;
        uint32_t chunk_size   = 0;
        std::memcpy(&chunk_fourcc, bytes + off, sizeof(chunk_fourcc));
        std::memcpy(&chunk_size, bytes + off + 4, sizeof(chunk_size));
        if (static_cast<size_t>(off) + 8 + chunk_size > container_bytes) {
            info.diagnostics = "Truncated DXBC chunk";
            return info;
        }
        if ((chunk_fourcc == kFourCcXs2 || chunk_fourcc == kFourCcXshd) &&
            chunk_size >= sizeof(Xs2ShaderHeader)) {
            Xs2ShaderHeader xs2{};
            std::memcpy(&xs2, bytes + off + 8, sizeof(xs2));
            if (xs2.code_offset_bytes + static_cast<size_t>(xs2.code_size_dwords) * 4 <= chunk_size &&
                xs2.code_size_dwords > 0) {
                info.has_rdna2_xs2 = true;
                info.xs2_microcode_words.resize(xs2.code_size_dwords);
                std::memcpy(
                    info.xs2_microcode_words.data(),
                    bytes + off + 8 + xs2.code_offset_bytes,
                    static_cast<size_t>(xs2.code_size_dwords) * 4);
                if (xs2.shader_stage == 0) info.stage = DxilShaderStage::Pixel;
                else if (xs2.shader_stage == 1) info.stage = DxilShaderStage::Vertex;
                else if (xs2.shader_stage == 5) info.stage = DxilShaderStage::Compute;
                info.valid = true;
            }
        }
    }

    if (!dxc_create_fn_) {
        return info;
    }

    auto create_instance = reinterpret_cast<DxcCreateInstanceProc>(dxc_create_fn_);
    IDxcUtils* utils = nullptr;
    if (FAILED(create_instance(CLSID_DxcUtils, __uuidof(IDxcUtils), reinterpret_cast<void**>(&utils))) || !utils) {
        return info;
    }

    // Use IDxcContainerReflection via libdxcompiler.so to extract DXC_PART_DXIL
    std::vector<uint8_t> normalized;
    const uint8_t* dxc_ptr = bytes;
    if (hdr.fourcc == kFourCcXbc0) {
        normalized.assign(bytes, bytes + container_bytes);
        std::memcpy(normalized.data(), &kFourCcDxbc, sizeof(kFourCcDxbc));
        dxc_ptr = normalized.data();
    }

    IDxcBlobEncoding* blob = nullptr;
    if (SUCCEEDED(utils->CreateBlobFromPinned(dxc_ptr, static_cast<UINT32>(container_bytes), DXC_CP_ACP, &blob)) && blob) {
        IDxcContainerReflection* reflection = nullptr;
        if (SUCCEEDED(create_instance(CLSID_DxcContainerReflection, __uuidof(IDxcContainerReflection), reinterpret_cast<void**>(&reflection))) && reflection) {
            if (SUCCEEDED(reflection->Load(blob))) {
                UINT32 dxil_idx = 0;
                if (SUCCEEDED(reflection->FindFirstPartKind(DXC_PART_DXIL, &dxil_idx))) {
                    IDxcBlob* dxil_part = nullptr;
                    if (SUCCEEDED(reflection->GetPartContent(dxil_idx, &dxil_part)) && dxil_part) {
                        const size_t part_sz = dxil_part->GetBufferSize();
                        if (part_sz > 0) {
                            info.has_dxil = true;
                            info.valid    = true;
                            info.dxil_part_bytes.resize(part_sz);
                            std::memcpy(info.dxil_part_bytes.data(), dxil_part->GetBufferPointer(), part_sz);
                        }
                        dxil_part->Release();
                    }
                }
            }
            reflection->Release();
        }

        // Disassemble DXIL container via IDxcCompiler3 to inspect signatures, bindings & IR ops
        if (info.has_dxil) {
            IDxcCompiler3* compiler = nullptr;
            if (SUCCEEDED(create_instance(CLSID_DxcCompiler, __uuidof(IDxcCompiler3), reinterpret_cast<void**>(&compiler))) && compiler) {
                DxcBuffer obj_buf{};
                obj_buf.Ptr      = dxc_ptr;
                obj_buf.Size     = container_bytes;
                obj_buf.Encoding = DXC_CP_ACP;

                IDxcResult* dis_res = nullptr;
                if (SUCCEEDED(compiler->Disassemble(&obj_buf, __uuidof(IDxcResult), reinterpret_cast<void**>(&dis_res))) && dis_res) {
                    IDxcBlobUtf8* dis_utf8 = nullptr;
                    if (SUCCEEDED(dis_res->GetOutput(DXC_OUT_DISASSEMBLY, __uuidof(IDxcBlobUtf8), reinterpret_cast<void**>(&dis_utf8), nullptr)) && dis_utf8) {
                        if (dis_utf8->GetStringPointer() && dis_utf8->GetStringLength() > 0) {
                            info.disassembly.assign(dis_utf8->GetStringPointer(), dis_utf8->GetStringLength());
                            ParseDisassemblyMetadata(info.disassembly, info);
                        }
                        dis_utf8->Release();
                    }
                    dis_res->Release();
                }
                compiler->Release();
            }
        }
        blob->Release();
    }

    utils->Release();
    return info;
}

SpirvCompileResult DxilSpirvCompiler::TranslateDxilContainerToSpirv(
    const void* container_data,
    size_t container_bytes,
    DxilShaderStage expected_stage) const {
    SpirvCompileResult out{};
    if (!IsAvailable()) {
        out.diagnostics = "libdxcompiler not loaded";
        return out;
    }

    const DxilContainerInfo info = InspectDxbcContainer(container_data, container_bytes);
    if (!info.valid || !info.has_dxil) {
        out.diagnostics = info.diagnostics.empty() ? "DXIL part not found in container" : info.diagnostics;
        return out;
    }

    if (expected_stage != DxilShaderStage::Unknown && info.stage != expected_stage) {
        out.diagnostics = "DXIL shader stage mismatch";
        return out;
    }

    const std::string hlsl = TranslateDxilToHlsl(info);
    if (hlsl.empty()) {
        out.diagnostics = "Failed to reconstruct SM 6.6 HLSL from DXIL container";
        return out;
    }

    const wchar_t* prof = L"cs_6_6";
    if (info.stage == DxilShaderStage::Vertex) prof = L"vs_6_6";
    else if (info.stage == DxilShaderStage::Pixel) prof = L"ps_6_6";

    const std::wstring w_entry = Utf8ToWide(info.entry_point.empty() ? "main" : info.entry_point);
    out = CompileHlslToSpirv(hlsl, w_entry, prof);
    if (out.success) {
        std::fprintf(stdout,
                     "[DXIL_SPIRV] Extracted & Translated DXBC/DXIL (%s, Entry='%s') -> Vulkan 1.3 SPIR-V (%zu words).\n",
                     (info.stage == DxilShaderStage::Vertex) ? "vs" :
                     (info.stage == DxilShaderStage::Pixel) ? "ps" : "cs",
                     out.entry_point.c_str(),
                     out.spirv_words.size());
    }
    return out;
}

} // namespace scarlett::shader_lifter
