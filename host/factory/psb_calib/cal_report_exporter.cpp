// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "cal_report_exporter.h"

#include "cal_station_config.h"
#include "platform_paths.h"

#include "PDFPage.h"
#include "PDFUsedFont.h"
#include "PDFWriter.h"
#include "PageContentContext.h"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <json/json.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace fs = std::filesystem;
using namespace PDFHummus;

namespace psb::cal::app {

namespace {

struct GlyphCapabilities {
    bool coreOk = false;
    bool hasMicro = false;
    bool hasOhm = false;
    bool hasLe = false;
    bool hasDeg = false;
    bool hasPm = false;
};

struct FontCandidate {
    std::string regularPath;
    long regularIndex = 0;
    std::string boldPath;
    long boldIndex = 0;
    std::string label;
};

std::string sanitizeFilenameComponent(const std::string& raw) {
    if (raw.empty()) {
        return "UNKNOWN_SN";
    }
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('_');
        }
    }
    return out;
}

std::string sanitizeTextSymbols(const std::string& text, const GlyphCapabilities& caps) {
    std::string s = text;
    auto replaceAll = [&](const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    // Always avoid U+2212 minus sign; render ASCII hyphen-minus '-' universally.
    replaceAll("\xE2\x88\x92", "-"); // −
    if (!caps.hasMicro) {
        replaceAll("\xC2\xB5", "u"); // µ
    }
    if (!caps.hasOhm) {
        replaceAll("\xCE\xA9", "Ohm"); // Ω
    }
    if (!caps.hasLe) {
        replaceAll("\xE2\x89\xA4", "<="); // ≤
    }
    if (!caps.hasDeg) {
        replaceAll("\xC2\xB0", "deg"); // °
    }
    if (!caps.hasPm) {
        replaceAll("\xC2\xB1", "+/-"); // ±
    }
    return s;
}

std::string formatCoeffTriplet(const AxisCoeffRegisters& c) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "(%u,%d,%+d)",
                  static_cast<unsigned>(c.k),
                  static_cast<int>(c.kExp),
                  static_cast<int>(c.b));
    return buf;
}

GlyphCapabilities probeGlyphCoverage(PDFUsedFont* font) {
    GlyphCapabilities caps;
    if (!font || !font->IsValid()) {
        return caps;
    }
    FreeTypeFaceWrapper* wrapper = font->GetFreeTypeFont();
    if (!wrapper || !wrapper->IsValid()) {
        return caps;
    }
    FT_Face face = *wrapper;
    if (!face) {
        return caps;
    }

    static const unsigned long kRequiredCodepoints[] = {
        'A', 'Z', 'a', 'z', '0', '9', '-', '+', '.', '/', ':', '(', ')', '%',
        0x6821, // 校
        0x51C6, // 准
        0x5408, // 合
        0x683C, // 格
        0x4E0D, // 不
        0x538B, // 压
        0x6D41, // 流
    };
    for (unsigned long cp : kRequiredCodepoints) {
        if (FT_Get_Char_Index(face, cp) == 0) {
            return caps;
        }
    }

    caps.coreOk = true;
    caps.hasMicro = FT_Get_Char_Index(face, 0x00B5) != 0;
    caps.hasOhm = FT_Get_Char_Index(face, 0x03A9) != 0;
    caps.hasLe = FT_Get_Char_Index(face, 0x2264) != 0;
    caps.hasDeg = FT_Get_Char_Index(face, 0x00B0) != 0;
    caps.hasPm = FT_Get_Char_Index(face, 0x00B1) != 0;
    return caps;
}

double measureTextWidth(PDFUsedFont* font, const std::string& text, double fontSize) {
    if (!font || text.empty()) {
        return 0.0;
    }
    const auto m = font->CalculateTextDimensions(text, 1000);
    return m.width * (fontSize / 1000.0);
}

size_t utf8CharLen(unsigned char lead) {
    if ((lead & 0x80) == 0) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

std::string elideUtf8ToWidth(PDFUsedFont* font,
                             const std::string& text,
                             double fontSize,
                             double maxWidthPt) {
    if (!font || maxWidthPt <= 8.0) {
        return "";
    }
    if (measureTextWidth(font, text, fontSize) <= maxWidthPt) {
        return text;
    }
    const std::string ellipsis = "...";
    std::vector<size_t> boundaries;
    boundaries.push_back(0);
    for (size_t i = 0; i < text.size();) {
        size_t len = utf8CharLen(static_cast<unsigned char>(text[i]));
        if (i + len > text.size()) {
            len = 1;
        }
        i += len;
        boundaries.push_back(i);
    }

    size_t lo = 0;
    size_t hi = boundaries.size() - 1;
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        std::string cand = text.substr(0, boundaries[mid]) + ellipsis;
        if (measureTextWidth(font, cand, fontSize) <= maxWidthPt) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    if (lo == 0) {
        return ellipsis;
    }
    return text.substr(0, boundaries[lo]) + ellipsis;
}

void drawTextAligned(PageContentContext* ctx,
                     PDFUsedFont* font,
                     double fontSize,
                     unsigned long rgb,
                     double x,
                     double y,
                     double boxW,
                     int align /*0=left,1=center,2=right*/,
                     const std::string& text,
                     const GlyphCapabilities& caps,
                     double minAutoFitPt = 0.0) {
    const std::string clean = sanitizeTextSymbols(text, caps);
    double effectiveSize = fontSize;
    if (minAutoFitPt > 0.0 && minAutoFitPt < fontSize) {
        while (effectiveSize > minAutoFitPt &&
               measureTextWidth(font, clean, effectiveSize) > boxW) {
            effectiveSize = std::max(minAutoFitPt, effectiveSize - 0.3);
        }
    }
    const std::string fitted = elideUtf8ToWidth(font, clean, effectiveSize, boxW);
    double drawX = x;
    if (align != 0) {
        const double w = measureTextWidth(font, fitted, effectiveSize);
        if (align == 1) {
            drawX = x + (boxW - w) * 0.5;
        } else if (align == 2) {
            drawX = x + boxW - w;
        }
    }
    ctx->WriteText(
        drawX, y, fitted,
        AbstractContentContext::TextOptions(font, effectiveSize, AbstractContentContext::eRGB, rgb));
}

void drawSolidLine(PageContentContext* ctx,
                   double x1,
                   double y1,
                   double x2,
                   double y2,
                   unsigned long rgb,
                   double width) {
    ctx->q();
    ctx->w(width);
    ctx->RG(((rgb >> 16) & 0xFF) / 255.0,
            ((rgb >> 8) & 0xFF) / 255.0,
            (rgb & 0xFF) / 255.0);
    ctx->m(x1, y1);
    ctx->l(x2, y2);
    ctx->S();
    ctx->Q();
}

void drawDashLine(PageContentContext* ctx,
                  double x1,
                  double y1,
                  double x2,
                  double y2,
                  unsigned long rgb,
                  double width,
                  double dashOn,
                  double dashOff) {
    ctx->q();
    ctx->w(width);
    ctx->RG(((rgb >> 16) & 0xFF) / 255.0,
            ((rgb >> 8) & 0xFF) / 255.0,
            (rgb & 0xFF) / 255.0);
    double pattern[2] = {dashOn, dashOff};
    ctx->d(pattern, 2, 0.0);
    ctx->m(x1, y1);
    ctx->l(x2, y2);
    ctx->S();
    ctx->Q();
}

std::vector<FontCandidate> buildFontCandidates(const CalExportOptions& opts) {
    std::vector<FontCandidate> out;

    if (!opts.fontRegularPath.empty()) {
        std::string bold = opts.fontBoldPath.empty() ? opts.fontRegularPath : opts.fontBoldPath;
        long boldIdx = opts.fontBoldPath.empty() ? opts.fontRegularIndex : opts.fontBoldIndex;
        out.push_back({opts.fontRegularPath, opts.fontRegularIndex, bold, boldIdx, "explicit-override"});
    }

    auto appendNotoDir = [&](const fs::path& dir, const std::string& labelPrefix) {
        const fs::path reg = dir / "NotoSansSC-Regular.otf";
        const fs::path bold = dir / "NotoSansSC-Bold.otf";
        std::error_code ec;
        if (fs::exists(reg, ec)) {
            out.push_back({
                reg.string(),
                0,
                fs::exists(bold, ec) ? bold.string() : reg.string(),
                0,
                labelPrefix + " (NotoSansSC)",
            });
        }
    };

    for (const auto& extra : opts.additionalFontDirs) {
        if (!extra.empty()) {
            appendNotoDir(fs::path(extra), "configured-font-dir");
        }
    }

    if (opts.allowBundledFontSearch) {
        const fs::path exeDir(psb::executableDir());
        appendNotoDir(exeDir / "fonts", "bundled-exe-fonts");
        appendNotoDir(exeDir.parent_path() / "fonts", "bundled-parent-fonts");
    }

    if (opts.allowOsFontFallback) {
#if defined(_WIN32)
        const char* windir = std::getenv("WINDIR");
        const fs::path fontsDir = fs::path(windir && *windir ? windir : "C:\\Windows") / "Fonts";
        auto addWin = [&](const char* regName, const char* boldName, long idx, const char* label) {
            const fs::path r = fontsDir / regName;
            const fs::path b = fontsDir / boldName;
            std::error_code ec;
            if (fs::exists(r, ec)) {
                out.push_back({r.string(), idx, fs::exists(b, ec) ? b.string() : r.string(), idx, label});
            }
        };
        addWin("msyh.ttc", "msyhbd.ttc", 0, "windows-msyh");
        addWin("simsun.ttc", "simhei.ttf", 0, "windows-simsun");
        addWin("simhei.ttf", "simhei.ttf", 0, "windows-simhei");
#else
        struct LinuxFontSpec {
            const char* reg;
            long regIdx;
            const char* bold;
            long boldIdx;
            const char* label;
        };
        static const LinuxFontSpec kLinuxSpecs[] = {
            {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 2,
             "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc", 2, "linux-noto-cjk-sc"},
            {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 0,
             "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc", 0, "linux-noto-cjk-0"},
            {"/usr/share/fonts/opentype/noto/NotoSansSC-Regular.otf", 0,
             "/usr/share/fonts/opentype/noto/NotoSansSC-Bold.otf", 0, "linux-noto-sc"},
            {"/usr/share/fonts/truetype/noto/NotoSansSC-Regular.ttf", 0,
             "/usr/share/fonts/truetype/noto/NotoSansSC-Bold.ttf", 0, "linux-noto-sc-ttf"},
            {"/usr/share/fonts/truetype/lxgw-wenkai/LXGWWenKai-Regular.ttf", 0,
             "/usr/share/fonts/truetype/lxgw-wenkai/LXGWWenKai-Bold.ttf", 0, "linux-lxgw-wenkai"},
            {"/usr/share/fonts/truetype/arphic/uming.ttc", 0,
             "/usr/share/fonts/truetype/arphic/uming.ttc", 0, "linux-arphic-uming"},
        };
        for (const auto& sp : kLinuxSpecs) {
            std::error_code ec;
            if (fs::exists(sp.reg, ec)) {
                const std::string b = fs::exists(sp.bold, ec) ? sp.bold : sp.reg;
                const long bi = fs::exists(sp.bold, ec) ? sp.boldIdx : sp.regIdx;
                out.push_back({sp.reg, sp.regIdx, b, bi, sp.label});
            }
        }
#endif
    }

    return out;
}

bool writeCompanionJson(const CalCertificateRecord& rec,
                        const std::string& jsonPath,
                        const std::string& pdfPath,
                        const std::string& mdPath,
                        std::string* errorOut) {
    Json::Value root(Json::objectValue);
    root["board_sn"] = rec.boardSn;
    root["timestamp"] = rec.timestampDisplay;
    root["board_type"] = rec.isHvb ? "jw_hvb" : "jw_lvb";
    root["board_label"] = rec.boardLabel;
    root["fw_proto"] = rec.fwProtoLabel;
    root["cal_mode"] = rec.instrumentalMode ? "instrumental" : "self_cal";
    root["cal_mode_zh"] = rec.instrumentalMode ? "仪器校准" : "自校准";
    root["fixture_id"] = rec.fixtureId;
    root["operator_id"] = rec.operatorId;
    root["reviewer_id"] = rec.reviewerId;
    root["dmm_idn"] = rec.dmmIdn;
    root["dmm_uri"] = rec.dmmUri;
    root["ambient"] = rec.ambientLabel;
    root["spec_criteria"] = rec.specCriteriaLabel;
    root["overall_pass"] = rec.overallPass;
    root["verdict"] = rec.overallPass ? "PASS" : "FAIL";
    root["verdict_zh"] = rec.overallPass ? "合格" : "不合格";
    root["overall_summary"] = rec.overallSummary;
    root["pdf_path"] = pdfPath;
    root["fallback_md_path"] = mdPath;

    Json::Value reasons(Json::arrayValue);
    for (const auto& r : rec.failureReasons) {
        reasons.append(r);
    }
    root["failure_reasons"] = std::move(reasons);

    auto coeffToJson = [](const AxisCoeffRegisters& a) {
        Json::Value obj(Json::objectValue);
        obj["k"] = static_cast<Json::UInt>(a.k);
        obj["exp"] = static_cast<Json::Int>(a.kExp);
        obj["b"] = static_cast<Json::Int>(a.b);
        return obj;
    };

    if (rec.isHvb) {
        Json::Value chArr(Json::arrayValue);
        for (const auto& c : rec.hvbChannels) {
            Json::Value item(Json::objectValue);
            item["ch"] = c.ch;
            item["pass"] = c.channelPass;
            item["max_residual_v"] = c.maxResidualV;
            item["load_verify_summary"] = c.loadVerifySummary;
            item["before"]["out"] = coeffToJson(c.beforeCal.out);
            item["before"]["meas_v"] = coeffToJson(c.beforeCal.measV);
            item["before"]["meas_i"] = coeffToJson(c.beforeCal.measI);
            item["after"]["out"] = coeffToJson(c.afterCal.out);
            item["after"]["meas_v"] = coeffToJson(c.afterCal.measV);
            item["after"]["meas_i"] = coeffToJson(c.afterCal.measI);

            Json::Value pts(Json::arrayValue);
            for (const auto& p : c.points) {
                Json::Value pj(Json::objectValue);
                pj["nominal_v"] = p.nominalV;
                pj["dac_code"] = static_cast<Json::UInt>(p.dacCode);
                pj["raw_v_mean"] = p.rawVMean;
                pj["raw_i_mean"] = p.rawIMean;
                pj["ref_volts"] = p.refVolts;
                pj["residual_v"] = p.residualV;
                pts.append(std::move(pj));
            }
            item["points"] = std::move(pts);
            chArr.append(std::move(item));
        }
        root["hvb_channels"] = std::move(chArr);
    } else {
        Json::Value lvbArr(Json::arrayValue);
        for (size_t i = 0; i < rec.lvbChannels.size(); ++i) {
            const auto& c = rec.lvbChannels[i];
            Json::Value item(Json::objectValue);
            item["ch"] = c.ch;
            item["b_old"] = c.bOld;
            item["b_new"] = c.bNew;
            item["mean_ma"] = c.meanMa;
            item["stdev_ma"] = c.stdevMa;
            item["committed"] = c.committed;
            item["skipped"] = c.skipped;
            item["skip_reason"] = c.skipReason;
            if (i < rec.lvbPostVerifyCurrentMa.size()) {
                item["post_verify_ma"] = rec.lvbPostVerifyCurrentMa[i];
            }
            if (i < rec.lvbPostVerifyPass.size()) {
                item["post_verify_pass"] = rec.lvbPostVerifyPass[i];
            }
            lvbArr.append(std::move(item));
        }
        root["lvb_channels"] = std::move(lvbArr);
    }

    Json::Value st(Json::objectValue);
    st["overall_pass"] = rec.selfTest.overallPass;
    st["reboot_ok"] = rec.selfTest.rebootOk;
    st["pre_reboot_uptime_s"] = static_cast<Json::UInt>(rec.selfTest.preRebootUptimeSec);
    st["post_reboot_uptime_s"] = static_cast<Json::UInt>(rec.selfTest.postRebootUptimeSec);
    st["reboot_detail"] = rec.selfTest.rebootDetail;
    st["nvs_readback_ok"] = rec.selfTest.nvsReadbackOk;
    st["nvs_fields_checked"] = rec.selfTest.nvsFieldsChecked;
    st["nvs_fields_matched"] = rec.selfTest.nvsFieldsMatched;
    st["functional_ok"] = rec.selfTest.functionalOk;
    st["safe_discharge_ok"] = rec.selfTest.safeDischargeOk;
    st["safe_discharge_detail"] = rec.selfTest.safeDischargeDetail;
    root["self_test"] = std::move(st);

    Json::StreamWriterBuilder builder;
    builder["indentation"] = "  ";
    builder["emitUTF8"] = true;
    std::ofstream ofs(jsonPath, std::ios::out | std::ios::trunc);
    if (!ofs) {
        if (errorOut) *errorOut = "Failed opening JSON report for writing: " + jsonPath;
        return false;
    }
    ofs << Json::writeString(builder, root) << '\n';
    ofs.flush();
    if (!ofs) {
        if (errorOut) *errorOut = "Failed writing JSON report: " + jsonPath;
        return false;
    }
    return true;
}

bool writeFallbackMarkdown(const CalCertificateRecord& rec,
                           const std::string& mdPath,
                           std::string* errorOut) {
    std::ofstream ofs(mdPath, std::ios::out | std::ios::trunc);
    if (!ofs) {
        if (errorOut) *errorOut = "Failed opening fallback Markdown report: " + mdPath;
        return false;
    }
    ofs << "# 健为高/低压电源板出厂校准报告 (Fallback Printable Record)\n\n";
    ofs << "**总评判定 (Verdict):** **"
        << (rec.overallPass ? "合格 / PASS (RELEASE)" : "不合格 / FAIL (REWORK)")
        << "**\n\n";
    ofs << "- 板卡序列号 (SN): `" << rec.boardSn << "`\n"
        << "- 校准方式 (Mode): `" << (rec.instrumentalMode ? "仪器校准 (Instrumental)" : "自校准 (Self-Calibration)") << "`\n"
        << "- 板型固件 (Board): `" << rec.boardLabel << " | " << rec.fwProtoLabel << "`\n"
        << "- 工装/操作员: `" << rec.fixtureId << " | " << rec.operatorId << " | " << rec.timestampDisplay << "`\n"
        << "- 基准仪表 (DMM): `" << (rec.dmmIdn.empty() ? "N/A (无外接仪表)" : rec.dmmIdn) << "`\n"
        << "- 环境温湿度: `" << rec.ambientLabel << "`\n"
        << "- 自检明细: `NVS " << rec.selfTest.nvsFieldsMatched << "/" << rec.selfTest.nvsFieldsChecked
        << " | Reboot=" << (rec.selfTest.rebootOk ? "OK" : "FAIL")
        << " | SafeDischarge=" << (rec.selfTest.safeDischargeOk ? "OK" : "FAIL") << "`\n\n";

    if (!rec.failureReasons.empty()) {
        ofs << "## 不合格原因 (Failure Reasons)\n";
        for (const auto& r : rec.failureReasons) {
            ofs << "- " << r << "\n";
        }
        ofs << "\n";
    }

    if (rec.isHvb) {
        ofs << "| 通道 | out (k,exp,b) | meas-v (k,exp,b) | meas-i (k,exp,b) | 拟合残差 | 负载复检 | 判定 |\n"
            << "| --- | --- | --- | --- | --- | --- | --- |\n";
        for (const auto& ch : rec.hvbChannels) {
            ofs << "| CH" << ch.ch
                << " | " << formatCoeffTriplet(ch.afterCal.out)
                << " | " << formatCoeffTriplet(ch.afterCal.measV)
                << " | " << formatCoeffTriplet(ch.afterCal.measI)
                << " | +/-" << std::fixed << std::setprecision(3) << ch.maxResidualV << " V"
                << " | " << ch.loadVerifySummary
                << " | " << (ch.channelPass ? "合格" : "不合格") << " |\n";
        }
    } else {
        ofs << "| 通道 | 旧零偏 b_old | 新零偏 b_new | 空载均值 (mA) | 噪声 (mA) | 判定 |\n"
            << "| --- | --- | --- | --- | --- | --- |\n";
        for (size_t i = 0; i < rec.lvbChannels.size(); ++i) {
            const auto& ch = rec.lvbChannels[i];
            const bool chPass = (i < rec.lvbPostVerifyPass.size()) ? rec.lvbPostVerifyPass[i] : ch.committed;
            ofs << "| CH" << ch.ch
                << " | " << ch.bOld
                << " | " << ch.bNew
                << " | " << std::fixed << std::setprecision(3) << ch.meanMa
                << " | " << ch.stdevMa
                << " | " << (chPass ? "合格" : "不合格") << " |\n";
        }
    }

    ofs << "\n校准员签字: ____________    复核员签字: ____________    日期: "
        << rec.dateOnly << "    质检专用章: [        ]\n";
    ofs.flush();
    return static_cast<bool>(ofs);
}

void drawHvbTableAndChart(PageContentContext* ctx,
                          PDFUsedFont* fontReg,
                          PDFUsedFont* fontBold,
                          const GlyphCapabilities& caps,
                          const CalCertificateRecord& rec,
                          double kMargin,
                          double kContentW,
                          double tblTop) {
    drawTextAligned(ctx, fontBold, 10.5, 0x1F2328, kMargin, tblTop, kContentW, 0,
                    "一、校准系数与闭环自检汇总 (Calibration Coefficients & Closed-Loop Self-Test)",
                    caps);

    const std::vector<double> colW = {32.0, 104.0, 104.0, 104.0, 48.0, 91.0, 40.0};
    const std::vector<std::string> headers = {
        "通道", "输出 out (k,exp,b)", "电压 meas-v", "电流 meas-i", "拟合残差", "负载/功能复检", "判定"
    };

    double rowH = 20.0;
    double curY = tblTop - 8.0 - rowH;
    ctx->DrawRectangle(kMargin, curY, kContentW, rowH,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, 0xEAECEF));
    ctx->DrawRectangle(kMargin, curY, kContentW, rowH,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0x8C959F, 0.7));
    double cx = kMargin;
    for (size_t c = 0; c < colW.size(); ++c) {
        if (c > 0) drawSolidLine(ctx, cx, curY, cx, curY + rowH, 0xD0D7DE, 0.6);
        drawTextAligned(ctx, fontBold, 8.0, 0x1F2328, cx + 3.0, curY + 6.5, colW[c] - 6.0, 1, headers[c], caps);
        cx += colW[c];
    }

    for (const auto& ch : rec.hvbChannels) {
        curY -= rowH;
        ctx->DrawRectangle(kMargin, curY, kContentW, rowH,
                           AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0xD0D7DE, 0.7));
        std::ostringstream resOss;
        resOss << "±" << std::fixed << std::setprecision(3) << ch.maxResidualV << " V";
        const std::vector<std::string> cells = {
            "CH" + std::to_string(ch.ch),
            formatCoeffTriplet(ch.afterCal.out),
            formatCoeffTriplet(ch.afterCal.measV),
            formatCoeffTriplet(ch.afterCal.measI),
            resOss.str(),
            ch.loadVerifySummary.empty() ? "-" : ch.loadVerifySummary,
            ch.channelPass ? "合格" : "不合格",
        };
        cx = kMargin;
        for (size_t c = 0; c < colW.size(); ++c) {
            if (c > 0) drawSolidLine(ctx, cx, curY, cx, curY + rowH, 0xD0D7DE, 0.6);
            unsigned long cellColor = 0x1F2328;
            if (c == colW.size() - 1) {
                cellColor = ch.channelPass ? 0x1A7F37 : 0xCF222E;
            }
            const int align = (c == 0 || c == colW.size() - 1) ? 1 : 0;
            const double minPt = (c >= 1 && c <= 3) ? 6.2 : 0.0;
            drawTextAligned(ctx, c == colW.size() - 1 ? fontBold : fontReg, 8.0, cellColor,
                            cx + 4.0, curY + 6.5, colW[c] - 8.0, align, cells[c], caps, minPt);
            cx += colW[c];
        }
    }

    curY -= 15.0;
    std::ostringstream detailOss;
    detailOss << "复检明细: 软重启=" << (rec.selfTest.rebootOk ? "通过" : "失败")
              << " (" << rec.selfTest.preRebootUptimeSec << "s->" << rec.selfTest.postRebootUptimeSec << "s)"
              << " | NVS 回读 " << rec.selfTest.nvsFieldsMatched << "/" << rec.selfTest.nvsFieldsChecked
              << " | 0V关断放电=" << (rec.selfTest.safeDischargeOk ? "通过(<20V)" : "失败");
    if (!rec.hvbChannels.empty()) {
        detailOss << " | 校准前 out=" << formatCoeffTriplet(rec.hvbChannels[0].beforeCal.out);
    }
    drawTextAligned(ctx, fontReg, 7.8, 0x57606A, kMargin, curY, kContentW, 0, detailOss.str(), caps);

    if (!rec.overallPass && !rec.failureReasons.empty()) {
        curY -= 24.0;
        ctx->DrawRectangle(kMargin, curY, kContentW, 19.0,
                           AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, 0xFFEBE9));
        ctx->DrawRectangle(kMargin, curY, kContentW, 19.0,
                           AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0xCF222E, 0.8));
        std::string joined = "不合格原因: ";
        for (size_t i = 0; i < rec.failureReasons.size(); ++i) {
            if (i > 0) joined += "; ";
            joined += rec.failureReasons[i];
        }
        drawTextAligned(ctx, fontBold, 7.8, 0xCF222E, kMargin + 6.0, curY + 6.0, kContentW - 12.0, 0, joined, caps);
    }

    // Section II: Vector Voltage Residual Curve
    const double plotSecY = curY - 22.0;
    drawTextAligned(ctx, fontBold, 10.5, 0x1F2328, kMargin, plotSecY, kContentW, 0,
                    "二、电压测量线性拟合残差曲线 (Voltage Fit Residuals vs Nominal Setpoint)",
                    caps);

    const double px = kMargin + 48.0;
    const double py = 166.0;
    const double pw = kContentW - 64.0;
    const double ph = std::max(140.0, plotSecY - 14.0 - py);

    ctx->DrawRectangle(px, py, pw, ph,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, 0xFFFFFF));
    ctx->DrawRectangle(px, py, pw, ph,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0x8C959F, 0.9));

    double xMin = 0.0;
    double xMax = 2000.0;
    double maxAbsRes = 0.25;
    bool hasAnyPts = false;
    for (const auto& ch : rec.hvbChannels) {
        for (const auto& pt : ch.points) {
            if (!hasAnyPts) {
                xMin = pt.nominalV;
                xMax = pt.nominalV;
                hasAnyPts = true;
            } else {
                xMin = std::min(xMin, pt.nominalV);
                xMax = std::max(xMax, pt.nominalV);
            }
            maxAbsRes = std::max(maxAbsRes, std::fabs(pt.residualV));
        }
    }

    if (!hasAnyPts) {
        drawTextAligned(ctx, fontReg, 9.5, 0x57606A, px, py + ph * 0.5, pw, 1,
                        "本次未采集到足够扫点数据 (Sweep terminated before fit)", caps);
        return;
    }

    const double xPad = std::max(50.0, (xMax - xMin) * 0.08);
    const double xLo = xMin - xPad;
    const double xHi = xMax + xPad;
    const double yLimit = std::ceil(maxAbsRes * 1.25 * 20.0) / 20.0;
    const double yLo = -yLimit;
    const double yHi = yLimit;

    auto sx = [&](double v) { return px + (v - xLo) / (xHi - xLo) * pw; };
    auto sy = [&](double v) { return py + (v - yLo) / (yHi - yLo) * ph; };

    for (int i = 0; i <= 4; ++i) {
        const double yv = yLo + (yHi - yLo) * i / 4.0;
        const double yy = sy(yv);
        drawSolidLine(ctx, px, yy, px + pw, yy, 0xEAECEF, 0.6);
        std::ostringstream oss;
        if (yv > 1e-9) oss << '+';
        oss << std::fixed << std::setprecision(2) << yv;
        drawTextAligned(ctx, fontReg, 7.8, 0x57606A, kMargin, yy - 3.0, 44.0, 2, oss.str(), caps);
    }
    drawDashLine(ctx, px, sy(0.0), px + pw, sy(0.0), 0x8C959F, 1.0, 4.0, 3.0);

    // X ticks from first non-empty channel
    const std::vector<HvbPointRecord>* xRefPts = nullptr;
    for (const auto& ch : rec.hvbChannels) {
        if (!ch.points.empty()) {
            xRefPts = &ch.points;
            break;
        }
    }
    if (xRefPts) {
        for (const auto& pt : *xRefPts) {
            const double xx = sx(pt.nominalV);
            drawSolidLine(ctx, xx, py, xx, py + ph, 0xF3F4F6, 0.6);
            std::ostringstream oss;
            oss << static_cast<int>(std::llround(pt.nominalV)) << " V";
            drawTextAligned(ctx, fontReg, 7.8, 0x57606A, xx - 22.0, py - 12.0, 44.0, 1, oss.str(), caps);
        }
    }
    drawTextAligned(ctx, fontReg, 8.2, 0x57606A, px, py - 24.0, pw, 1,
                    "标称输出电压 Nominal Voltage (V)", caps);

    static const unsigned long kPalette[] = {0x1F6FEB, 0x8250DF, 0x2DA44E, 0xBF8700};
    for (size_t idx = 0; idx < rec.hvbChannels.size(); ++idx) {
        const auto& ch = rec.hvbChannels[idx];
        if (ch.points.empty()) continue;
        const unsigned long col = kPalette[idx % 4];
        const double r = ((col >> 16) & 0xFF) / 255.0;
        const double g = ((col >> 8) & 0xFF) / 255.0;
        const double b = (col & 0xFF) / 255.0;

        ctx->q();
        ctx->w(1.8);
        ctx->RG(r, g, b);
        if (idx > 0) {
            double pat[2] = {5.0, 2.5};
            ctx->d(pat, 2, 0.0);
        }
        ctx->m(sx(ch.points[0].nominalV), sy(ch.points[0].residualV));
        for (size_t p = 1; p < ch.points.size(); ++p) {
            ctx->l(sx(ch.points[p].nominalV), sy(ch.points[p].residualV));
        }
        ctx->S();
        ctx->Q();

        for (size_t p = 0; p < ch.points.size(); ++p) {
            const double mx = sx(ch.points[p].nominalV);
            const double my = sy(ch.points[p].residualV);
            ctx->DrawCircle(mx, my, 3.2,
                            AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, col));
            ctx->DrawCircle(mx, my, 3.2,
                            AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0xFFFFFF, 0.7));
            if (idx == 0 || rec.hvbChannels.size() == 1) {
                std::ostringstream oss;
                if (ch.points[p].residualV > 0.0) oss << '+';
                oss << std::fixed << std::setprecision(3) << ch.points[p].residualV << " V";
                const double ly = (ch.points[p].residualV >= 0.0) ? (my + 6.5) : (my - 12.5);
                drawTextAligned(ctx, fontReg, 7.0, 0x1F2328, mx - 24.0, ly, 48.0, 1, oss.str(), caps);
            }
        }

        // Legend item in top-right of plot box
        const double legX = px + pw - 58.0 * static_cast<double>(rec.hvbChannels.size()) +
                            58.0 * static_cast<double>(idx);
        const double legY = py + ph - 12.0;
        drawSolidLine(ctx, legX, legY + 3.0, legX + 14.0, legY + 3.0, col, 2.0);
        drawTextAligned(ctx, fontBold, 7.5, col, legX + 17.0, legY, 36.0, 0,
                        "CH" + std::to_string(ch.ch), caps);
    }
}

void drawLvbTableAndChart(PageContentContext* ctx,
                          PDFUsedFont* fontReg,
                          PDFUsedFont* fontBold,
                          const GlyphCapabilities& caps,
                          const CalCertificateRecord& rec,
                          double kMargin,
                          double kContentW,
                          double tblTop) {
    drawTextAligned(ctx, fontBold, 10.5, 0x1F2328, kMargin, tblTop, kContentW, 0,
                    "一、10通道电流零偏校准与闭环自检汇总 (10-CH Zero-Offset & Self-Test)",
                    caps);

    const std::vector<double> colW = {46.0, 72.0, 72.0, 88.0, 74.0, 121.0, 50.0};
    const std::vector<std::string> headers = {
        "通道", "旧零偏 b_old", "新零偏 b_new", "空载均值 (mA)", "噪声 σ (mA)", "闭环复检电流", "判定"
    };

    const double headH = 18.0;
    const double rowH = 15.2;
    double curY = tblTop - 7.0 - headH;
    ctx->DrawRectangle(kMargin, curY, kContentW, headH,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, 0xEAECEF));
    ctx->DrawRectangle(kMargin, curY, kContentW, headH,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0x8C959F, 0.7));
    double cx = kMargin;
    for (size_t c = 0; c < colW.size(); ++c) {
        if (c > 0) drawSolidLine(ctx, cx, curY, cx, curY + headH, 0xD0D7DE, 0.6);
        drawTextAligned(ctx, fontBold, 7.8, 0x1F2328, cx + 3.0, curY + 5.5, colW[c] - 6.0, 1, headers[c], caps);
        cx += colW[c];
    }

    const size_t nRows = std::min<size_t>(rec.lvbChannels.size(), 10);
    for (size_t i = 0; i < nRows; ++i) {
        const auto& ch = rec.lvbChannels[i];
        curY -= rowH;
        ctx->DrawRectangle(kMargin, curY, kContentW, rowH,
                           AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0xD0D7DE, 0.7));

        const double postMa = (i < rec.lvbPostVerifyCurrentMa.size()) ? rec.lvbPostVerifyCurrentMa[i] : 0.0;
        const bool chPass = (i < rec.lvbPostVerifyPass.size()) ? rec.lvbPostVerifyPass[i] : (ch.committed && !ch.skipped);

        std::ostringstream meanOss, sdOss, postOss;
        meanOss << std::fixed << std::setprecision(3) << ch.meanMa;
        sdOss << std::fixed << std::setprecision(3) << ch.stdevMa;
        if (ch.skipped) {
            postOss << "跳过 (" << ch.skipReason << ")";
        } else {
            postOss << std::fixed << std::setprecision(3) << postMa << " mA (<=50)";
        }

        const std::vector<std::string> cells = {
            "CH" + std::to_string(ch.ch),
            std::to_string(ch.bOld),
            std::to_string(ch.bNew),
            meanOss.str(),
            sdOss.str(),
            postOss.str(),
            chPass ? "合格" : "不合格",
        };
        cx = kMargin;
        for (size_t c = 0; c < colW.size(); ++c) {
            if (c > 0) drawSolidLine(ctx, cx, curY, cx, curY + rowH, 0xD0D7DE, 0.6);
            unsigned long cellColor = 0x1F2328;
            if (c == colW.size() - 1) cellColor = chPass ? 0x1A7F37 : 0xCF222E;
            const int align = (c == 0 || c == colW.size() - 1 || c == 1 || c == 2) ? 1 : 0;
            drawTextAligned(ctx, c == colW.size() - 1 ? fontBold : fontReg, 7.6, cellColor,
                            cx + 3.0, curY + 4.2, colW[c] - 6.0, align, cells[c], caps);
            cx += colW[c];
        }
    }

    curY -= 14.0;
    std::ostringstream detailOss;
    detailOss << "复检明细: 软重启=" << (rec.selfTest.rebootOk ? "通过" : "失败")
              << " (" << rec.selfTest.preRebootUptimeSec << "s->" << rec.selfTest.postRebootUptimeSec << "s)"
              << " | NVS 零偏回读 " << rec.selfTest.nvsFieldsMatched << "/" << rec.selfTest.nvsFieldsChecked
              << " | 继电器安全断开确认=" << (rec.selfTest.safeDischargeOk ? "通过" : "失败");
    drawTextAligned(ctx, fontReg, 7.8, 0x57606A, kMargin, curY, kContentW, 0, detailOss.str(), caps);

    if (!rec.overallPass && !rec.failureReasons.empty()) {
        curY -= 22.0;
        ctx->DrawRectangle(kMargin, curY, kContentW, 18.0,
                           AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, 0xFFEBE9));
        ctx->DrawRectangle(kMargin, curY, kContentW, 18.0,
                           AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0xCF222E, 0.8));
        std::string joined = "不合格原因: ";
        for (size_t i = 0; i < rec.failureReasons.size(); ++i) {
            if (i > 0) joined += "; ";
            joined += rec.failureReasons[i];
        }
        drawTextAligned(ctx, fontBold, 7.6, 0xCF222E, kMargin + 6.0, curY + 5.5, kContentW - 12.0, 0, joined, caps);
    }

    // Section II: 10-Channel Pre vs Post Zero-Offset Bar Chart
    const double plotSecY = curY - 19.0;
    drawTextAligned(ctx, fontBold, 10.5, 0x1F2328, kMargin, plotSecY, kContentW, 0,
                    "二、10通道校准前后空载零点偏移对比 (|I_zero| Before vs After Calibration, mA)",
                    caps);

    const double px = kMargin + 44.0;
    const double py = 160.0;
    const double pw = kContentW - 56.0;
    const double ph = std::max(120.0, plotSecY - 14.0 - py);

    ctx->DrawRectangle(px, py, pw, ph,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, 0xFFFFFF));
    ctx->DrawRectangle(px, py, pw, ph,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0x8C959F, 0.9));

    if (nRows == 0) {
        drawTextAligned(ctx, fontReg, 9.5, 0x57606A, px, py + ph * 0.5, pw, 1,
                        "无通道采样数据 (No channel calibration records)", caps);
        return;
    }

    double yMax = 60.0;
    for (size_t i = 0; i < nRows; ++i) {
        yMax = std::max(yMax, std::fabs(rec.lvbChannels[i].meanMa));
        if (i < rec.lvbPostVerifyCurrentMa.size()) {
            yMax = std::max(yMax, std::fabs(rec.lvbPostVerifyCurrentMa[i]));
        }
    }
    yMax = std::ceil((yMax * 1.15) / 10.0) * 10.0;
    auto sy = [&](double v) { return py + std::min(1.0, std::max(0.0, v / yMax)) * ph; };

    for (int i = 0; i <= 4; ++i) {
        const double yv = yMax * i / 4.0;
        const double yy = sy(yv);
        drawSolidLine(ctx, px, yy, px + pw, yy, 0xEAECEF, 0.6);
        std::ostringstream oss;
        oss << static_cast<int>(std::llround(yv));
        drawTextAligned(ctx, fontReg, 7.6, 0x57606A, kMargin, yy - 3.0, 40.0, 2, oss.str(), caps);
    }

    // Limit line at 50 mA
    if (50.0 <= yMax) {
        drawDashLine(ctx, px, sy(50.0), px + pw, sy(50.0), 0xCF222E, 1.0, 4.0, 3.0);
        drawTextAligned(ctx, fontBold, 7.2, 0xCF222E, px + 4.0, sy(50.0) + 3.0, 90.0, 0, "上限 50 mA", caps);
    }

    const double groupW = pw / static_cast<double>(nRows);
    const double barW = std::min(14.0, groupW * 0.30);
    for (size_t i = 0; i < nRows; ++i) {
        const double gx = px + (static_cast<double>(i) + 0.5) * groupW;
        const double preAbs = std::fabs(rec.lvbChannels[i].meanMa);
        const double postAbs = (i < rec.lvbPostVerifyCurrentMa.size())
                                   ? std::fabs(rec.lvbPostVerifyCurrentMa[i])
                                   : 0.0;
        const double preH = std::max(1.0, sy(preAbs) - py);
        const double postH = std::max(1.0, sy(postAbs) - py);

        ctx->DrawRectangle(gx - barW - 1.5, py, barW, preH,
                           AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, 0x8C959F));
        const unsigned long postCol = (postAbs <= 50.0) ? 0x1F6FEB : 0xCF222E;
        ctx->DrawRectangle(gx + 1.5, py, barW, postH,
                           AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, postCol));

        drawTextAligned(ctx, fontReg, 7.5, 0x57606A, gx - 16.0, py - 11.0, 32.0, 1,
                        "CH" + std::to_string(rec.lvbChannels[i].ch), caps);
    }
    drawTextAligned(ctx, fontReg, 7.6, 0x57606A, px + pw - 160.0, py + ph - 12.0, 155.0, 2,
                    "灰: 校准前零偏 | 蓝/红: 校准后复检", caps);
}

} // namespace

CalExportOutcome PdfWriterReportExporter::exportReport(const CalCertificateRecord& record,
                                                     const CalExportOptions& opts) {
    CalExportOutcome out;

    const std::string snSafe = sanitizeFilenameComponent(record.boardSn);
    const std::string tsSafe = record.timestampCompact.empty() ? "report" : record.timestampCompact;
    fs::path pdfPath;
    fs::path jsonPath;
    fs::path mdPath;

    if (!opts.explicitPdfPath.empty()) {
        pdfPath = fs::path(opts.explicitPdfPath);
        fs::path stem = pdfPath.parent_path() / pdfPath.stem();
        jsonPath = stem.string() + ".json";
        mdPath = stem.string() + ".md";
    } else {
        const fs::path dir = opts.outputDir.empty() ? fs::path(defaultCalReportDir()) : fs::path(opts.outputDir);
        const fs::path base = dir / (snSafe + "_" + tsSafe);
        pdfPath = base.string() + ".pdf";
        jsonPath = base.string() + ".json";
        mdPath = base.string() + ".md";
    }

    std::error_code dirEc;
    if (pdfPath.has_parent_path()) {
        fs::create_directories(pdfPath.parent_path(), dirEc);
        if (dirEc) {
            out.warningOrError = "Failed creating report directory '" + pdfPath.parent_path().string() +
                                 "': " + dirEc.message();
            return out;
        }
    }

    out.pdfPath = pdfPath.string();
    out.jsonPath = jsonPath.string();

    std::string ioErr;
    if (!writeCompanionJson(record, out.jsonPath, out.pdfPath, mdPath.string(), &ioErr)) {
        out.warningOrError = ioErr;
        return out;
    }

    const std::vector<FontCandidate> candidates = buildFontCandidates(opts);
    PDFWriter pdf;
    PDFUsedFont* fontReg = nullptr;
    PDFUsedFont* fontBold = nullptr;
    GlyphCapabilities caps;
    std::string chosenFontLabel;
    bool pdfStarted = false;

    for (const auto& cand : candidates) {
        PDFWriter tryPdf;
        if (tryPdf.StartPDF(out.pdfPath, ePDFVersion14) != eSuccess) {
            out.warningOrError = "Cannot open output PDF file: " + out.pdfPath;
            return out;
        }
        PDFUsedFont* r = tryPdf.GetFontForFile(cand.regularPath, cand.regularIndex);
        PDFUsedFont* b = tryPdf.GetFontForFile(cand.boldPath, cand.boldIndex);
        const GlyphCapabilities rCaps = probeGlyphCoverage(r);
        const GlyphCapabilities bCaps = probeGlyphCoverage(b);
        if (r && b && rCaps.coreOk && bCaps.coreOk) {
            chosenFontLabel = cand.label + " (" + cand.regularPath + ")";
            // Open the actual writer now with the verified font pair.
            tryPdf.Reset();
            std::error_code rmEc;
            fs::remove(pdfPath, rmEc);
            if (pdf.StartPDF(out.pdfPath, ePDFVersion14) == eSuccess) {
                fontReg = pdf.GetFontForFile(cand.regularPath, cand.regularIndex);
                fontBold = pdf.GetFontForFile(cand.boldPath, cand.boldIndex);
                caps = probeGlyphCoverage(fontReg);
                pdfStarted = (fontReg != nullptr && fontBold != nullptr && caps.coreOk);
            }
            if (pdfStarted) {
                break;
            }
        } else {
            tryPdf.Reset();
            std::error_code rmEc;
            fs::remove(pdfPath, rmEc);
        }
    }

    if (!pdfStarted) {
        // P3 fail-safe degradation: keep JSON and emit printable Markdown certificate.
        out.pdfPath.clear();
        out.fallbackMdPath = mdPath.string();
        if (!writeFallbackMarkdown(record, out.fallbackMdPath, &ioErr)) {
            out.warningOrError = ioErr;
            return out;
        }
        out.ok = true;
        out.pdfGenerated = false;
        out.usedFallbackMd = true;
        out.warningOrError = "No CJK+ASCII-capable TTF/OTF/TTC font passed pre-flight; exported companion .json and fallback .md instead.";
        return out;
    }

    // Single-page A4 Portrait: 595 x 842 pt
    constexpr double kPageW = 595.0;
    constexpr double kPageH = 842.0;
    constexpr double kMargin = 36.0;
    constexpr double kContentW = kPageW - 2.0 * kMargin; // 523 pt

    PDFPage* page = new PDFPage();
    page->SetMediaBox(PDFRectangle(0, 0, kPageW, kPageH));
    PageContentContext* ctx = pdf.StartPageContentContext(page);

    // 1. Header + Verdict Stamp Box
    const double yTop = kPageH - 42.0;
    drawTextAligned(ctx, fontBold, 16.0, 0x1F2328, kMargin, yTop, 385.0, 0,
                    "健为高/低压电源板出厂校准报告", caps);
    drawTextAligned(ctx, fontReg, 9.2, 0x57606A, kMargin, yTop - 16.0, 385.0, 0,
                    "PSB Factory Calibration Certificate (Traceable Single-Page A4)", caps);

    const unsigned long stampBg = record.overallPass ? 0xDAFBE1 : 0xFFEBE9;
    const unsigned long stampFg = record.overallPass ? 0x1A7F37 : 0xCF222E;
    const std::string stampTitle = record.overallPass ? "合格" : "不合格";
    const std::string stampSub = record.overallPass ? "PASS / RELEASE" : "FAIL / REWORK";
    constexpr double kStampW = 114.0;
    constexpr double kStampH = 42.0;
    const double stampX = kPageW - kMargin - kStampW;
    const double stampY = yTop - 22.0;
    ctx->DrawRectangle(stampX, stampY, kStampW, kStampH,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, stampBg));
    ctx->DrawRectangle(stampX, stampY, kStampW, kStampH,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, stampFg, 1.8));
    drawTextAligned(ctx, fontBold, 15.0, stampFg, stampX, stampY + 20.0, kStampW, 1, stampTitle, caps);
    drawTextAligned(ctx, fontBold, 7.8, stampFg, stampX, stampY + 7.0, kStampW, 1, stampSub, caps);

    drawSolidLine(ctx, kMargin, stampY - 10.0, kPageW - kMargin, stampY - 10.0, 0x1F2328, 1.2);

    // 2. Metadata Grid (width-measured, zero column collision)
    const double metaTop = stampY - 25.0;
    constexpr double kBoxH = 74.0;
    ctx->DrawRectangle(kMargin, metaTop - kBoxH + 14.0, kContentW, kBoxH,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eFill, AbstractContentContext::eRGB, 0xF6F8FA));
    ctx->DrawRectangle(kMargin, metaTop - kBoxH + 14.0, kContentW, kBoxH,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0xD0D7DE, 0.8));

    struct MetaRow { std::string l1, v1, l2, v2; };
    const std::string modeLabel = record.instrumentalMode ? "仪器校准 (Instrumental)" : "自校准 (Self-Calibration)";
    const std::string dmmDisplay = record.dmmIdn.empty() ? "无外接仪表 / 空载自校准" : record.dmmIdn;
    const std::string opDisplay =
        (record.fixtureId.empty() ? "-" : record.fixtureId) + " | " +
        (record.operatorId.empty() ? "OP" : record.operatorId) + " | " +
        (record.dateOnly.empty() ? record.timestampDisplay : record.dateOnly);
    const std::vector<MetaRow> metaRows = {
        {"板卡序列号 (SN):", record.boardSn, "校准方式 (Mode):", modeLabel},
        {"板型固件 (Board):", record.boardLabel + " | " + record.fwProtoLabel, "工装/操作员:", opDisplay},
        {"基准仪表 (DMM):", dmmDisplay, "环境温湿度:", record.ambientLabel},
        {"技术条件:", record.specCriteriaLabel, "自检总评:", record.overallSummary},
    };
    for (size_t i = 0; i < metaRows.size(); ++i) {
        const double ry = metaTop - static_cast<double>(i) * 17.5;
        drawTextAligned(ctx, fontBold, 8.2, 0x57606A, kMargin + 6.0, ry, 82.0, 0, metaRows[i].l1, caps);
        drawTextAligned(ctx, fontReg, 8.2, 0x1F2328, kMargin + 90.0, ry, 178.0, 0, metaRows[i].v1, caps);
        drawTextAligned(ctx, fontBold, 8.2, 0x57606A, kMargin + 274.0, ry, 76.0, 0, metaRows[i].l2, caps);
        drawTextAligned(ctx, fontReg, 8.2, record.overallPass || i != 3 ? 0x1F2328 : 0xCF222E,
                        kMargin + 354.0, ry, 163.0, 0, metaRows[i].v2, caps);
    }

    // 3 & 4. Coefficient Summary Table + Vector Plot
    const double tblTop = metaTop - kBoxH - 4.0;
    if (record.isHvb) {
        drawHvbTableAndChart(ctx, fontReg, fontBold, caps, record, kMargin, kContentW, tblTop);
    } else {
        drawLvbTableAndChart(ctx, fontReg, fontBold, caps, record, kMargin, kContentW, tblTop);
    }

    // 5. Bottom Signature & Stamp Footer
    constexpr double kFootY = 44.0;
    drawSolidLine(ctx, kMargin, kFootY + 72.0, kPageW - kMargin, kFootY + 72.0, 0xD0D7DE, 1.0);
    const std::string opLine = "校准员签字 (Operator): " +
                               (record.operatorId.empty() ? "__________________"
                                                          : (record.operatorId + " / ____________"));
    const std::string revLine = "复核员签字 (Reviewer): " +
                                (record.reviewerId.empty() ? "__________________"
                                                           : (record.reviewerId + " / ____________"));
    drawTextAligned(ctx, fontReg, 9.2, 0x1F2328, kMargin, kFootY + 44.0, 240.0, 0, opLine, caps);
    drawTextAligned(ctx, fontReg, 9.2, 0x1F2328, kMargin, kFootY + 14.0, 210.0, 0, revLine, caps);
    drawTextAligned(ctx, fontReg, 9.2, 0x1F2328, kMargin + 225.0, kFootY + 14.0, 150.0, 0,
                    "日期 (Date): " + record.dateOnly, caps);

    const double qcx = kPageW - kMargin - 125.0;
    ctx->DrawRectangle(qcx, kFootY, 125.0, 62.0,
                       AbstractContentContext::GraphicOptions(AbstractContentContext::eStroke, AbstractContentContext::eRGB, 0x8C959F, 1.0));
    drawTextAligned(ctx, fontBold, 9.0, 0x57606A, qcx, kFootY + 43.0, 125.0, 1, "质检专用章", caps);
    drawTextAligned(ctx, fontReg, 8.0, 0x8C959F, qcx, kFootY + 14.0, 125.0, 1, "(QC Stamp)", caps);

    if (pdf.EndPageContentContext(ctx) != eSuccess ||
        pdf.WritePageAndRelease(page) != eSuccess ||
        pdf.EndPDF() != eSuccess) {
        out.warningOrError = "PDF-Writer failed finalizing single-page A4 document: " + out.pdfPath;
        return out;
    }

    out.ok = true;
    out.pdfGenerated = true;
    out.usedFallbackMd = false;
    out.fontUsed = chosenFontLabel;
    return out;
}

CalCertificateRecord makeSampleHvbCertificate(bool pass, bool instrumental) {
    CalCertificateRecord rec;
    rec.boardSn = pass ? "jw_hvb_revB_01" : "jw_hvb_revB_02";
    rec.timestampDisplay = "2026-12-17 18:30:00";
    rec.timestampCompact = "20261217_183000";
    rec.dateOnly = "2026-12-17";
    rec.isHvb = true;
    rec.instrumentalMode = instrumental;
    rec.boardLabel = "jw_hvb (rev B)";
    rec.fwProtoLabel = "FW v0.94.0 (Proto 4.0)";
    rec.fixtureId = instrumental ? "FIX-HVB-01" : "UNLOADED";
    rec.operatorId = "yong";
    rec.reviewerId = "qc01";
    rec.dmmIdn = instrumental ? "Hantek, HDM3065_2000V_50A, CN2515013002455, 2.0.0.6" : "";
    rec.dmmUri = instrumental ? "scpi://192.168.101.9:5025" : "manual";
    rec.ambientLabel = "18.5 °C / 33.2 %RH / 1024.1 hPa";
    rec.specCriteriaLabel = instrumental ? "残差 ≤ ±5.0 V | 负载 1 GΩ / 2 GΩ | ±7%"
                                         : "空载线性度 ≤ ±5.0 V | NVS 回读校验";
    rec.overallPass = pass;
    rec.overallSummary = pass ? "全部通过 (NVS 重启 + 负载验证)"
                              : "不合格 (CH0 负载电流超差 / 复测)";
    if (!pass) {
        rec.failureReasons.push_back("CH0 1800V 负载电流实测 2012.0 nA (+11.8% > ±7%)");
        rec.failureReasons.push_back("请检查 SW_LOAD0 1 GΩ 接线或重新校准 CH0");
    }

    HvbChannelCertSummary ch0;
    ch0.ch = 0;
    ch0.beforeCal.out = {32300120, -4, -100, true};
    ch0.beforeCal.measV = {238012345, -9, 120, true};
    ch0.beforeCal.measI = {149086155, -8, -1500, true};
    ch0.afterCal.out = {32437250, -4, -40, true};
    ch0.afterCal.measV = {239869926, -9, -241, true};
    ch0.afterCal.measI = {149086155, -8, -2302, true};
    ch0.maxResidualV = 0.166;
    ch0.loadVerifySummary = pass ? (instrumental ? "1833.9 nA (+1.92%)" : "1799.8 V (空载OK)")
                                 : "2012.0 nA (+11.8%)";
    ch0.channelPass = pass;
    ch0.points = {
        {200.0, 616, true, 20, 8.33e5, 0.0, 200.0, -0.154},
        {600.0, 1848, true, 15, 2.50e6, 0.0, 600.0, 0.066},
        {1000.0, 3080, true, 10, 4.17e6, 0.0, 1000.0, 0.166},
        {1400.0, 4312, true, 8, 5.83e6, 0.0, 1400.0, 0.087},
        {1800.0, 5545, true, 5, 7.50e6, 0.0, 1800.0, -0.165},
    };

    HvbChannelCertSummary ch1;
    ch1.ch = 1;
    ch1.beforeCal.out = {32280100, -4, 40, true};
    ch1.beforeCal.measV = {237512300, -9, 80, true};
    ch1.beforeCal.measI = {146881825, -8, -1000, true};
    ch1.afterCal.out = {32421400, -4, 80, true};
    ch1.afterCal.measV = {238512400, -9, -210, true};
    ch1.afterCal.measI = {146881825, -8, -1800, true};
    ch1.maxResidualV = 0.161;
    ch1.loadVerifySummary = instrumental ? "937.0 nA (+4.13%)" : "1800.1 V (空载OK)";
    ch1.channelPass = true;
    ch1.points = {
        {200.0, 616, true, 20, 8.38e5, 0.0, 200.0, -0.095},
        {600.0, 1848, true, 15, 2.51e6, 0.0, 600.0, 0.042},
        {1000.0, 3080, true, 10, 4.19e6, 0.0, 1000.0, 0.128},
        {1400.0, 4312, true, 8, 5.87e6, 0.0, 1400.0, 0.055},
        {1800.0, 5545, true, 5, 7.55e6, 0.0, 1800.0, -0.161},
    };

    rec.hvbChannels = {ch0, ch1};
    rec.selfTest.overallPass = pass;
    rec.selfTest.rebootOk = true;
    rec.selfTest.preRebootUptimeSec = 142;
    rec.selfTest.postRebootUptimeSec = 3;
    rec.selfTest.nvsReadbackOk = true;
    rec.selfTest.nvsFieldsChecked = 18;
    rec.selfTest.nvsFieldsMatched = 18;
    rec.selfTest.functionalOk = pass;
    rec.selfTest.safeDischargeOk = true;
    return rec;
}

CalCertificateRecord makeSampleLvbCertificate(bool pass) {
    CalCertificateRecord rec;
    rec.boardSn = "JW-LVB-0001";
    rec.timestampDisplay = "2026-12-17 18:45:00";
    rec.timestampCompact = "20261217_184500";
    rec.dateOnly = "2026-12-17";
    rec.isHvb = false;
    rec.instrumentalMode = false;
    rec.boardLabel = "jw_lvb (rev A, 10-CH)";
    rec.fwProtoLabel = "FW v0.94.0 (Proto 4.0)";
    rec.fixtureId = "LVB-OPEN-BENCH";
    rec.operatorId = "yong";
    rec.reviewerId = "qc01";
    rec.dmmIdn.clear();
    rec.dmmUri = "manual";
    rec.ambientLabel = "21.2 °C / 36.0 %RH";
    rec.specCriteriaLabel = "10通道继电器吸合空载 | ≤ ±50 mA | NVS 校验";
    rec.overallPass = pass;
    rec.overallSummary = pass ? "全部通过 (NVS 重启 + 10CH 复检)"
                              : "不合格 (CH3 零偏超差)";
    if (!pass) {
        rec.failureReasons.push_back("CH3 复检空载电流 +74.0 mA (> ±50 mA)");
    }

    for (int ch = 0; ch < 10; ++ch) {
        LvbZeroOffsetChannelResult item;
        item.ch = ch;
        item.bOld = static_cast<int32_t>((-10 + ch) * 1000);
        item.meanMa = (ch % 2 == 0 ? 1.0 : -1.0) * (82.125 + ch * 7.5);
        item.stdevMa = 4.215;
        item.bNew = static_cast<int32_t>(item.bOld - static_cast<int32_t>(std::llround(item.meanMa * 1000.0)));
        item.committed = true;
        item.sampleCount = 20;
        rec.lvbChannels.push_back(item);

        const double postMa = (!pass && ch == 3) ? 74.0 : (static_cast<double>(ch % 5) - 2.0) * 3.5;
        rec.lvbPostVerifyCurrentMa.push_back(postMa);
        rec.lvbPostVerifyPass.push_back(!(!pass && ch == 3));
    }

    rec.selfTest.overallPass = pass;
    rec.selfTest.rebootOk = true;
    rec.selfTest.preRebootUptimeSec = 88;
    rec.selfTest.postRebootUptimeSec = 2;
    rec.selfTest.nvsReadbackOk = true;
    rec.selfTest.nvsFieldsChecked = 10;
    rec.selfTest.nvsFieldsMatched = 10;
    rec.selfTest.functionalOk = pass;
    rec.selfTest.safeDischargeOk = true;
    return rec;
}

} // namespace psb::cal::app
