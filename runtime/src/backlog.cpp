// Dialogue backlog (setting dialogue_log, default 1; reddit UchiLazuli 12-03): the last kBacklogMax lines of the game's
// message window (story events, NPC talk, Tiki), with the talker's name, so a line skipped by a fast press can be read
// again. overlay.cpp shows them (R3 or Tab while a message window is up); this file records them on the game thread.
// The message window (Lua MessageWindow / AddMessageWindow / SetTalkerName bindings, table at 0x7e5534..) sets its text
// through four setters, all (window, ...): a UTF-8 string (0x25914c set, 0x2591f4 add) or a message file text by index
// (0x259224 set, 0x2592d4 add); the talker name through 0x259608 (window, UTF-8 name, ?). Message file = msg resource
// object, +4 = its msbt data (TXT2 read as in camp_settings.cpp). Tags in the text (0x0e group type size params / 0x0f
// group type) are dropped, except the voice tag (group 4 type 0, params u16 length + file stem, e.g.
// EVT_m1033_01_0001_pc1002 = Sound/Voice/Jp/<stem>.adx in pack_040_sound): kept per line for the backlog's replay.
// Debug: NX_BACKLOG_LOG=1 logs every line (and the raw bytes of tagged ones).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <string>

#include "rt.h"

using namespace rt;

namespace {
std::mutex g_lock;
std::deque<BacklogLine> g_lines;  // oldest first
std::string g_talker;             // the latest talker name (game thread)
std::string g_voice;              // voice stem of the text clean() just read (game thread)
std::atomic<uint32_t> g_msg_vt{0};          // the message window's vtable (from the first text set)
std::atomic<int64_t> g_msg_seen_ms{0};      // ui_manager_update found a message window (ms clock)
std::atomic<uint32_t> g_serial{0};

bool enabled() {  // live: the F1 menu / Settings page set NX_DIALOGUE_LOG
    const char* e = getenv("NX_DIALOGUE_LOG");
    return !e || atoi(e) != 0;
}
bool dbg() {
    static const bool on = getenv("NX_BACKLOG_LOG") != nullptr;
    return on;
}
int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// msbt text -> plain UTF-8: tags out, page breaks / newlines kept as '\n', runs of blanks folded
std::string clean(const uint8_t* p, size_t n, bool* tagged) {
    std::string s;
    g_voice.clear();
    for (size_t i = 0; i < n;) {
        const uint8_t b = p[i];
        if (b == 0) break;
        if (b == 0x0e && i + 7 <= n) {  // tag: group u16, type u16, param size u16, params
            *tagged = true;
            const size_t ps = p[i + 5] | p[i + 6] << 8;
            if ((p[i + 1] | p[i + 2] << 8) == 4 && (p[i + 3] | p[i + 4] << 8) == 0 && ps >= 2 && i + 7 + ps <= n) {  // voice
                const size_t len = std::min<size_t>(p[i + 7] | p[i + 8] << 8, ps - 2);
                g_voice.assign((const char*)p + i + 9, len);
                g_voice.erase(std::find(g_voice.begin(), g_voice.end(), char(0)), g_voice.end());
            }
            i += 7 + ps;
            continue;
        }
        if (b == 0x0f && i + 5 <= n) { *tagged = true; i += 5; continue; }  // tag end: group u16, type u16
        if (b == '\r') { i++; continue; }
        s += (char)b, i++;
    }
    std::string out;  // trim blanks at the ends of lines
    for (char ch : s) {
        if (ch == '\n') while (!out.empty() && out.back() == ' ') out.pop_back();
        if (ch == ' ' && (out.empty() || out.back() == '\n' || out.back() == ' ')) continue;
        out += ch;
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '\n')) out.pop_back();
    return out;
}

void hexlog(const char* what, const uint8_t* p, size_t n) {
    std::string h;
    for (size_t i = 0; i < n && i < 160; i++) {
        char b[4];
        snprintf(b, sizeof b, "%02x", p[i]);
        h += b;
    }
    log("backlog: %s raw %s", what, h.c_str());
}

std::string from_cstr(uint32_t a, const char* what) {
    if (!a) return {};
    const uint8_t* p = (const uint8_t*)GPTR(a);
    size_t n = 0;
    while (n < 4096 && p[n]) n++;
    bool tagged = false;
    std::string s = clean(p, n, &tagged);
    if (dbg() && tagged) hexlog(what, p, n);
    return s;
}

// msbt text by index from a message resource (+4 = msbt data, TXT2 table as in camp_settings.cpp)
std::string from_msg(uint32_t file, uint32_t idx) {
    const uint32_t data = file ? ld32(file + 4) : 0;
    if (!data || (int32_t)ld32(data + 0x14) < 0) return {};
    const uint32_t ent = ld32(data + 0xc) + ld32(data + 0x14) * 0x10, sec = ld32(ent), n = ld32(sec), size = ld32(ent + 8);
    if (!sec || idx >= n || n > 100000) return {};
    const uint32_t a = sec + ld32(sec + 4 + 4 * idx), e = sec + (idx + 1 < n ? ld32(sec + 8 + 4 * idx) : size);
    if (e <= a || e - a > 16384) return {};
    bool tagged = false;
    std::string s = clean((const uint8_t*)GPTR(a), e - a, &tagged);
    if (dbg() && tagged) hexlog("msg", (const uint8_t*)GPTR(a), e - a);
    return s;
}

void record(uint32_t win, std::string text, bool add) {
    const std::string voice = g_voice;  // from the clean() that made `text`
    if (!enabled()) return;
    g_msg_vt = ld32(win);
    g_msg_seen_ms = now_ms();
    if (text.empty()) return;
    std::lock_guard<std::mutex> l(g_lock);
    if (add && !g_lines.empty()) {
        g_lines.back().text += "\n" + text;
        if (g_lines.back().voice.empty()) g_lines.back().voice = voice;
    } else {
        if (!g_lines.empty() && g_lines.back().text == text && g_lines.back().speaker == g_talker) return;  // shown again
        g_lines.push_back({g_talker, text, voice});
        while (g_lines.size() > kBacklogMax) g_lines.pop_front();
    }
    g_serial++;
    if (dbg()) log("backlog: %s [%s] %s%s%s", add ? "add" : "line", g_talker.c_str(), text.c_str(), voice.empty() ? "" : " | voice ", voice.c_str());
}
}  // namespace

HLE_FN(msgwin_set_text, "msgwin_set_text") {  // (window, UTF-8 text)
    const uint32_t w = c->r[0], s = c->r[1];
    record(w, from_cstr(s, "text"), false);
    call_unhooked(c, "msgwin_set_text", {w, s});
}
HLE_FN(msgwin_add_text, "msgwin_add_text") {
    const uint32_t w = c->r[0], s = c->r[1];
    record(w, from_cstr(s, "text"), true);
    call_unhooked(c, "msgwin_add_text", {w, s});
}
HLE_FN(msgwin_set_msg, "msgwin_set_msg") {  // (window, message file, text index)
    const uint32_t w = c->r[0], f = c->r[1], i = c->r[2];
    record(w, from_msg(f, i), false);
    call_unhooked(c, "msgwin_set_msg", {w, f, i});
}
HLE_FN(msgwin_add_msg, "msgwin_add_msg") {
    const uint32_t w = c->r[0], f = c->r[1], i = c->r[2];
    record(w, from_msg(f, i), true);
    call_unhooked(c, "msgwin_add_msg", {w, f, i});
}
HLE_FN(msgwin_set_talker, "msgwin_set_talker") {  // (window, UTF-8 name, ?)
    const uint32_t w = c->r[0], s = c->r[1], v = c->r[2];
    if (enabled()) {
        g_talker = from_cstr(s, "talker");
        if (dbg()) log("backlog: talker [%s]", g_talker.c_str());
    }
    call_unhooked(c, "msgwin_set_talker", {w, s, v});
}

// The talker name as a message file text (0x25987c: window, msg resource, index, ?, ? on the stack; Lua SetTalkerName
// with a file + label) or by label in the game's name file (0x2598f8: window, msg resource, UTF-8 label, ?, ?; the
// one-argument SetTalkerName). The 5th argument stays on the caller's stack, so passing r0..r3 on keeps it.
HLE_FN(msgwin_talker_msg, "msgwin_talker_msg") {
    const uint32_t w = c->r[0], f = c->r[1], i = c->r[2], x = c->r[3];
    if (enabled()) {
        g_talker = from_msg(f, i);
        if (dbg()) log("backlog: talker [%s] (msg %u)", g_talker.c_str(), i);
    }
    call_unhooked(c, "msgwin_talker_msg", {w, f, i, x});
}
HLE_FN(msgwin_talker_label, "msgwin_talker_label") {
    const uint32_t w = c->r[0], f = c->r[1], lbl = c->r[2], x = c->r[3];
    if (enabled() && f && lbl) {
        Cpu keep = *c;
        const uint32_t i = gcall(c, 0x5c210c, {f, lbl});  // label -> index (the binding's own lookup)
        *c = keep;
        g_talker = (int32_t)i >= 0 ? from_msg(f, i) : from_cstr(lbl, "label");
        if (dbg()) log("backlog: talker [%s] (label %s)", g_talker.c_str(), (const char*)GPTR(lbl));
    }
    call_unhooked(c, "msgwin_talker_label", {w, f, lbl, x});
}

namespace rt {
// hle_sys.cpp ui_manager_update (game thread, every frame): is a message window among the UI widgets?
void backlog_scan_widgets(uint32_t m) {
    const uint32_t vt = g_msg_vt;
    if (!vt || !enabled()) return;
    int guard = 0;
    for (uint32_t n = ld32(m); n && guard < 512; n = ld32(n + 4), guard++) {
        const uint32_t w = ld32(n + 8);
        if (w && ld32(w) == vt) { g_msg_seen_ms = now_ms(); return; }
    }
}
bool backlog_active() { return enabled() && now_ms() - g_msg_seen_ms < 250; }
uint32_t backlog_serial() { return g_serial; }
std::vector<BacklogLine> backlog_lines() {
    std::lock_guard<std::mutex> l(g_lock);
    return {g_lines.begin(), g_lines.end()};
}
}  // namespace rt
