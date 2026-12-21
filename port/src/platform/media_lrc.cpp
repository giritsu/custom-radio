#include "media_lrc.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cmath>

namespace fm::platform {
namespace {

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && static_cast<unsigned char>(s[a]) <= ' ') ++a;
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= ' ') --b;
    return s.substr(a, b - a);
}

std::string strip_enhanced(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '<') {
            const size_t close = s.find('>', i);
            if (close != std::string::npos) {
                double stamp = 0;
                if (parse_lrc_stamp(s.substr(i + 1, close - i - 1), stamp)) {
                    i = close + 1;
                    continue;
                }
            }
        }
        out += s[i++];
    }
    return out;
}

} // namespace

bool parse_lrc_stamp(const std::string& tag, double& seconds)
{
    const std::string s = trim(tag);
    if (s.empty()) return false;
    double parts[3]{};
    int count = 0;
    size_t pos = 0;
    while (count < 3) {
        const size_t colon = s.find(':', pos);
        const std::string piece = colon == std::string::npos ? s.substr(pos) : s.substr(pos, colon - pos);
        if (piece.empty()) return false;
        const size_t dot = piece.find('.');
        const std::string whole = dot == std::string::npos ? piece : piece.substr(0, dot);
        const std::string fraction = dot == std::string::npos ? std::string() : piece.substr(dot + 1);
        if (whole.empty() || whole.find_first_not_of("0123456789") != std::string::npos ||
            (!fraction.empty() && fraction.find_first_not_of("0123456789") != std::string::npos)) return false;
        char* end = nullptr;
        const double value = std::strtod(piece.c_str(), &end);
        if (!end || *end || !std::isfinite(value)) return false;
        parts[count++] = value;
        if (colon == std::string::npos) break;
        pos = colon + 1;
    }
    if (count == 2) seconds = parts[0] * 60 + parts[1];
    else if (count == 3) seconds = parts[0] * 3600 + parts[1] * 60 + parts[2];
    else return false;
    // Seconds must remain within their minute when minutes or hours precede them.
    return parts[count - 1] < 60.0;
}

std::vector<LyricLine> parse_lrc(const std::string& text)
{
    std::vector<LyricLine> out;
    int offset_ms = 0;
    size_t start = 0;
    while (start <= text.size()) {
        size_t nl = text.find('\n', start);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(start, nl - start);
        start = nl == text.size() ? text.size() + 1 : nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xef &&
            static_cast<unsigned char>(line[1]) == 0xbb && static_cast<unsigned char>(line[2]) == 0xbf) line.erase(0, 3);
        std::vector<double> times;
        size_t i = 0;
        for (;;) {
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
            if (i >= line.size() || line[i] != '[') break;
            const size_t close = line.find(']', i);
            if (close == std::string::npos) break;
            const std::string tag = line.substr(i + 1, close - i - 1);
            double stamp = 0;
            if (parse_lrc_stamp(tag, stamp)) {
                times.push_back(stamp);
            } else {
                std::string lower = tag;
                for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (lower.starts_with("offset:")) offset_ms = std::atoi(tag.c_str() + 7);
            }
            i = close + 1;
        }
        if (times.empty()) continue;
        const std::string value = trim(strip_enhanced(line.substr(i)));
        for (double stamp : times) out.push_back({stamp - offset_ms / 1000.0, value});
    }
    std::stable_sort(out.begin(), out.end(), [](const LyricLine& a, const LyricLine& b) { return a.t < b.t; });
    return out;
}

} // namespace fm::platform
