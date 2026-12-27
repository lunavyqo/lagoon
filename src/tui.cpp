#include "chaos/tui.hpp"

#include "tui_canvas.hpp"

#include "chaos/attempts.hpp"
#include "chaos/claims.hpp"
#include "chaos/clipboard.hpp"
#include "chaos/launch.hpp"
#include "chaos/load.hpp"
#include "chaos/modules.hpp"
#include "chaos/prioritize.hpp"
#include "chaos/prompt.hpp"
#include "chaos/templates.hpp"
#include "chaos/util.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <iostream>
#include <optional>
#include <sstream>
#include <unordered_set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <cerrno>
#include <csignal>
#endif

namespace chaos {
namespace {

enum class Screen { Overview, Priorities, Prompt, Claims };
enum class MatchFilter { All, Unmatched, Matched };

struct Key {
    enum class Code { Char, Up, Down, Left, Right, Enter, Esc, Backspace, Tab, BackTab, PageUp, PageDown, Home, End, Resize, None };
    Code code = Code::None;
    char ch = 0;
    bool shift = false;
    bool ctrl = false;
};

constexpr Screen loaded_screens[] = {Screen::Overview, Screen::Priorities, Screen::Prompt, Screen::Claims};
constexpr int loaded_screen_count = static_cast<int>(sizeof(loaded_screens) / sizeof(loaded_screens[0]));

class Terminal {
public:
    Terminal() { open(); }
    ~Terminal() { close(); }
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    [[nodiscard]] bool ok() const { return ok_; }
    [[nodiscard]] int rows() const { return rows_; }
    [[nodiscard]] int cols() const { return cols_; }
    void refresh_size();
    void present(const std::string& frame);
    [[nodiscard]] Key read_key();

private:
    void open();
    void close();
    bool ok_ = false;
    int rows_ = 24;
    int cols_ = 80;
#ifdef _WIN32
    HANDLE input_ = nullptr;
    HANDLE output_ = nullptr;
    DWORD input_mode_ = 0;
    DWORD output_mode_ = 0;
#else
    termios original_{};
    struct sigaction previous_winch_{};
#endif
};

#ifndef _WIN32
volatile std::sig_atomic_t window_resized = 0;

void note_window_resized(int) { window_resized = 1; }
#endif

void Terminal::refresh_size() {
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (GetConsoleScreenBufferInfo(output_, &info)) {
        rows_ = static_cast<int>(info.srWindow.Bottom) - static_cast<int>(info.srWindow.Top) + 1;
        cols_ = static_cast<int>(info.srWindow.Right) - static_cast<int>(info.srWindow.Left) + 1;
    }
#else
    winsize size{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_row > 0 && size.ws_col > 0) {
        rows_ = static_cast<int>(size.ws_row);
        cols_ = static_cast<int>(size.ws_col);
    }
#endif
    if (rows_ < 8) {
        rows_ = 24;
    }
    if (cols_ < 40) {
        cols_ = 80;
    }
}

void Terminal::open() {
#ifdef _WIN32
    input_ = GetStdHandle(STD_INPUT_HANDLE);
    output_ = GetStdHandle(STD_OUTPUT_HANDLE);
    if (input_ == nullptr || input_ == INVALID_HANDLE_VALUE || output_ == nullptr || output_ == INVALID_HANDLE_VALUE) {
        return;
    }
    if (GetConsoleMode(input_, &input_mode_) == FALSE || GetConsoleMode(output_, &output_mode_) == FALSE) {
        return;
    }
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    SetConsoleMode(output_, output_mode_ | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    // Virtual-terminal input turns Tab into a bare control character and drops the
    // virtual key. Page switches need VK_TAB, so leave that mode off.
    SetConsoleMode(input_, ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS);
    DWORD written = 0;
    // 234 is #1c1c1c. OSC 11 paints the window padding, which SGR cannot reach.
    const char* enter = "\033[?1049h\033[?25l\033]11;#1c1c1c\a";
    WriteFile(output_, enter, static_cast<DWORD>(std::char_traits<char>::length(enter)), &written, nullptr);
#else
    if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &original_) != 0) {
        return;
    }
    termios raw = original_;
    raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO));
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
        return;
    }
    struct sigaction action{};
    action.sa_handler = note_window_resized;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    sigaction(SIGWINCH, &action, &previous_winch_);
    std::cout << "\033[?1049h\033[?25l\033]11;#1c1c1c\a" << std::flush;
#endif
    ok_ = true;
    refresh_size();
}

void Terminal::close() {
    if (!ok_) {
        return;
    }
#ifdef _WIN32
    DWORD written = 0;
    const char* leave = "\033[0m\033[?25h\033[?1049l\033]111\a";
    WriteFile(output_, leave, static_cast<DWORD>(std::char_traits<char>::length(leave)), &written, nullptr);
    SetConsoleMode(input_, input_mode_);
    SetConsoleMode(output_, output_mode_);
#else
    std::cout << "\033[0m\033[?25h\033[?1049l\033]111\a" << std::flush;
    sigaction(SIGWINCH, &previous_winch_, nullptr);
    tcsetattr(STDIN_FILENO, TCSANOW, &original_);
#endif
    ok_ = false;
}

void Terminal::present(const std::string& frame) {
#ifdef _WIN32
    DWORD written = 0;
    WriteFile(output_, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr);
#else
    std::cout << frame << std::flush;
#endif
}

Key Terminal::read_key() {
    Key key;
#ifdef _WIN32
    while (true) {
        const int previous_rows = rows_;
        const int previous_cols = cols_;
        const DWORD wait = WaitForSingleObject(input_, 50);
        if (wait == WAIT_TIMEOUT) {
            refresh_size();
            if (rows_ != previous_rows || cols_ != previous_cols) {
                key.code = Key::Code::Resize;
                return key;
            }
            continue;
        }
        if (wait != WAIT_OBJECT_0) {
            return key;
        }
        INPUT_RECORD record{};
        DWORD read = 0;
        if (!ReadConsoleInputW(input_, &record, 1, &read) || read == 0) {
            return key;
        }
        if (record.EventType == WINDOW_BUFFER_SIZE_EVENT) {
            for (;;) {
                DWORD pending = 0;
                if (GetNumberOfConsoleInputEvents(input_, &pending) == FALSE || pending == 0) {
                    break;
                }
                INPUT_RECORD next{};
                DWORD got = 0;
                if (PeekConsoleInputW(input_, &next, 1, &got) == FALSE || got == 0 || next.EventType != WINDOW_BUFFER_SIZE_EVENT) {
                    break;
                }
                ReadConsoleInputW(input_, &next, 1, &got);
            }
            key.code = Key::Code::Resize;
            return key;
        }
        if (record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) {
            continue;
        }
        const auto& event = record.Event.KeyEvent;
        key.shift = (event.dwControlKeyState & SHIFT_PRESSED) != 0;
        key.ctrl = (event.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
        switch (event.wVirtualKeyCode) {
        case VK_UP:
            key.code = Key::Code::Up;
            return key;
        case VK_DOWN:
            key.code = Key::Code::Down;
            return key;
        case VK_LEFT:
            key.code = Key::Code::Left;
            return key;
        case VK_RIGHT:
            key.code = Key::Code::Right;
            return key;
        case VK_RETURN:
            key.code = Key::Code::Enter;
            return key;
        case VK_ESCAPE:
            key.code = Key::Code::Esc;
            return key;
        case VK_BACK:
            key.code = Key::Code::Backspace;
            return key;
        case VK_TAB:
            key.code = key.shift ? Key::Code::BackTab : Key::Code::Tab;
            return key;
        case VK_PRIOR:
            key.code = Key::Code::PageUp;
            return key;
        case VK_NEXT:
            key.code = Key::Code::PageDown;
            return key;
        case VK_HOME:
            key.code = Key::Code::Home;
            return key;
        case VK_END:
            key.code = Key::Code::End;
            return key;
        default:
            break;
        }
        const wchar_t ch = event.uChar.UnicodeChar;
        if (ch == L'\t') {
            key.code = key.shift ? Key::Code::BackTab : Key::Code::Tab;
            return key;
        }
        if (ch == 0x1B) {
            std::string seq;
            for (int step = 0; step < 8; ++step) {
                if (WaitForSingleObject(input_, 20) != WAIT_OBJECT_0) {
                    break;
                }
                INPUT_RECORD next{};
                DWORD got = 0;
                if (PeekConsoleInputW(input_, &next, 1, &got) == FALSE || got == 0 || next.EventType != KEY_EVENT) {
                    break;
                }
                if (!next.Event.KeyEvent.bKeyDown) {
                    ReadConsoleInputW(input_, &next, 1, &got);
                    continue;
                }
                const wchar_t next_ch = next.Event.KeyEvent.uChar.UnicodeChar;
                if (next_ch < 32 || next_ch >= 127) {
                    break;
                }
                ReadConsoleInputW(input_, &next, 1, &got);
                seq.push_back(static_cast<char>(next_ch));
                if (seq == "[A" || seq == "OA") {
                    key.code = Key::Code::Up;
                    return key;
                }
                if (seq == "[B" || seq == "OB") {
                    key.code = Key::Code::Down;
                    return key;
                }
                if (seq == "[C" || seq == "OC") {
                    key.code = Key::Code::Right;
                    return key;
                }
                if (seq == "[D" || seq == "OD") {
                    key.code = Key::Code::Left;
                    return key;
                }
                if (seq == "[H" || seq == "OH" || seq == "[1~") {
                    key.code = Key::Code::Home;
                    return key;
                }
                if (seq == "[F" || seq == "OF" || seq == "[4~") {
                    key.code = Key::Code::End;
                    return key;
                }
                if (seq == "[Z") {
                    key.code = Key::Code::BackTab;
                    return key;
                }
                if (seq == "[5~") {
                    key.code = Key::Code::PageUp;
                    return key;
                }
                if (seq == "[6~") {
                    key.code = Key::Code::PageDown;
                    return key;
                }
                if (seq != "[" && seq != "O" && seq != "[1" && seq != "[4" && seq != "[5" && seq != "[6") {
                    break;
                }
            }
            key.code = Key::Code::Esc;
            return key;
        }
        if (ch >= 32 && ch < 127) {
            key.code = Key::Code::Char;
            key.ch = static_cast<char>(ch);
            return key;
        }
    }
#else
    if (window_resized != 0) {
        window_resized = 0;
        key.code = Key::Code::Resize;
        return key;
    }
    unsigned char ch = 0;
    if (read(STDIN_FILENO, &ch, 1) != 1) {
        if (errno == EINTR || window_resized != 0) {
            window_resized = 0;
            key.code = Key::Code::Resize;
        }
        return key;
    }
    if (ch == 3) {
        key.code = Key::Code::Char;
        key.ch = 'q';
        key.ctrl = true;
        return key;
    }
    if (ch == 127 || ch == 8) {
        key.code = Key::Code::Backspace;
        return key;
    }
    if (ch == '\r' || ch == '\n') {
        key.code = Key::Code::Enter;
        return key;
    }
    if (ch == '\t') {
        key.code = Key::Code::Tab;
        return key;
    }
    if (ch != 27) {
        key.code = Key::Code::Char;
        key.ch = static_cast<char>(ch);
        key.shift = ch >= 'A' && ch <= 'Z';
        return key;
    }
    pollfd fd{};
    fd.fd = STDIN_FILENO;
    fd.events = POLLIN;
    if (poll(&fd, 1, 20) <= 0) {
        key.code = Key::Code::Esc;
        return key;
    }
    unsigned char seq[8]{};
    const auto count = read(STDIN_FILENO, seq, sizeof(seq));
    if (count <= 0) {
        key.code = Key::Code::Esc;
        return key;
    }
    if (seq[0] == '[') {
        if (seq[1] == 'A') {
            key.code = Key::Code::Up;
        } else if (seq[1] == 'B') {
            key.code = Key::Code::Down;
        } else if (seq[1] == 'C') {
            key.code = Key::Code::Right;
        } else if (seq[1] == 'D') {
            key.code = Key::Code::Left;
        } else if (seq[1] == 'H') {
            key.code = Key::Code::Home;
        } else if (seq[1] == 'F') {
            key.code = Key::Code::End;
        } else if (seq[1] == 'Z') {
            key.code = Key::Code::BackTab;
        } else if (seq[1] == '5') {
            key.code = Key::Code::PageUp;
        } else if (seq[1] == '6') {
            key.code = Key::Code::PageDown;
        } else {
            key.code = Key::Code::Esc;
        }
        return key;
    }
    key.code = Key::Code::Esc;
    return key;
#endif
}

std::optional<std::filesystem::path> existing_decompiler_dir() {
    if (const auto value = product_env("DECOMPILER_DIR")) {
        const auto path = path_from_utf8(trim_copy(*value));
        std::error_code error;
        if (std::filesystem::is_directory(path, error)) {
            return path;
        }
    }
    for (const char* fallback : {"hexrays_out", "ghidra_out", "build/ida/decompiled"}) {
        const auto local = path_from_utf8(fallback);
        std::error_code error;
        if (std::filesystem::is_directory(local, error)) {
            return local;
        }
    }
    return std::nullopt;
}

struct App {
    HttpClient client;
    TemplateStore templates = TemplateStore::load();
    Screen screen = Screen::Overview;
    bool quit = false;
    bool help = false;
    bool searching = false;
    bool quick_edit = false;
    bool agent_picker = false;
    std::string status;
    std::string search;
    std::string prompt_text;
    std::string claims_status = "no session";
    std::size_t list_sel = 0;
    std::size_t module_sel = 0;
    std::size_t agent_sel = 0;
    int prompt_scroll = 0;
    int detail_scroll = 0;
    int list_scroll = 0;
    MatchFilter match_filter = MatchFilter::All;
    ModuleSort module_sort = ModuleSort::Name;
    PriorityMode priority = PriorityMode::Nearly;
    bool near_miss = true;
    bool decompiler = true;
    std::optional<std::string> quick;
    std::optional<ChaosDb> db;
    std::optional<DataSource> source;
    std::optional<DetailCache> cache;
    std::optional<ClaimsSession> session = ClaimsSession::load();
    std::optional<std::filesystem::path> initial_checkout;
    std::optional<std::string> local_repo;
    std::unordered_map<std::string, std::string> locked;
    BatchSlots batches;
    std::vector<std::string> visible;
    std::vector<std::string> module_names;
    std::vector<ModuleAgg> module_aggs;
    std::string pinned_module;
    std::optional<std::string> focus_id;
    std::optional<AttemptLog> attempt_log;
    bool attempt_log_loaded = false;

    void on_key(const Key& key);
    [[nodiscard]] std::string frame(int rows, int cols);
    [[nodiscard]] std::string batch_summary() const;
    [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>> batch_at(const std::string& id) const;
    [[nodiscard]] bool load_explicit(const std::string* input, const std::string* repo, const std::string* branch,
                                     const std::string* preferred_atlas_url);
    void bind_checkout();
    void refresh_claims();
    void rebuild();
    [[nodiscard]] std::string prompt_function_id() const;
    [[nodiscard]] std::string render_function_prompt(const std::string& id, const std::filesystem::path* context_cwd = nullptr);
    void rebuild_prompt();
    [[nodiscard]] PromptOptions options() const;
    [[nodiscard]] ProjectConfig project_config() const;
    [[nodiscard]] const ChaosFunction* selected() const;
    [[nodiscard]] bool function_locked_by_other(const std::string& id) const;
    void move_list(int delta);
    void toggle_batch();
    void launch(AgentKind kind);
    void claim_ids(const std::vector<std::string>& ids);
};

const ChaosFunction* App::selected() const {
    if (!db || list_sel >= visible.size()) {
        return nullptr;
    }
    return db->find_by_id(visible[list_sel]);
}

ProjectConfig App::project_config() const {
    if (db && db->project) {
        return *db->project;
    }
    return {};
}

PromptOptions App::options() const {
    PromptOptions opts;
    opts.claims_session = session;
    opts.include_near_miss_draft = near_miss;
    opts.include_decompiler_draft = decompiler;
    opts.decompiler_dir = existing_decompiler_dir();
    if (local_repo) {
        opts.local_repo = path_from_utf8(*local_repo);
    } else if (const auto repo = product_env("LOCAL_REPO")) {
        const auto path = path_from_utf8(trim_copy(*repo));
        std::error_code error;
        if (std::filesystem::is_directory(path, error)) {
            opts.local_repo = path;
        }
    }
    opts.quick_addition = quick;
    return opts;
}

void App::rebuild() {
    visible.clear();
    if (!db) {
        return;
    }
    const std::string needle = ascii_lower(search);
    auto accept = [&](const ChaosFunction& function) {
        if (match_filter == MatchFilter::Unmatched && function.matched) {
            return false;
        }
        if (match_filter == MatchFilter::Matched && !function.matched) {
            return false;
        }
        if (!needle.empty() && !contains_ignore_ascii_case(function.name, needle) && !contains_ignore_ascii_case(function.module, needle) &&
            !contains_ignore_ascii_case(function.id, needle)) {
            return false;
        }
        return true;
    };
    if (screen == Screen::Priorities) {
        const auto rows = priority_rows(db->functions, locked, priority);
        for (const auto* function : rows) {
            if (accept(*function)) {
                visible.push_back(function->id);
            }
        }
    } else {
        std::unordered_map<std::string, ModuleAgg> aggs;
        std::vector<std::string> modules;
        for (const auto& function : db->functions) {
            auto& agg = aggs[function.module];
            if (aggs[function.module].total == 0 && agg.total == 0) {
                modules.push_back(function.module);
            }
            ++agg.total;
            agg.bytes += function.size;
            if (function.matched) {
                ++agg.matched;
            }
        }
        std::erase_if(modules, [&](const std::string& name) {
            const auto& agg = aggs[name];
            if (match_filter == MatchFilter::Unmatched) {
                return agg.total == 0 || agg.matched >= agg.total;
            }
            if (match_filter == MatchFilter::Matched) {
                return agg.matched == 0;
            }
            return agg.total == 0;
        });
        std::vector<std::pair<std::string, ModuleAgg>> rows;
        rows.reserve(modules.size());
        for (const auto& name : modules) {
            rows.emplace_back(name, aggs[name]);
        }
        sort_modules(modules, rows, module_sort);
        module_names = std::move(modules);
        module_aggs.clear();
        module_aggs.reserve(module_names.size());
        for (const auto& name : module_names) {
            module_aggs.push_back(aggs[name]);
        }
        if (!pinned_module.empty()) {
            const auto found = std::find(module_names.begin(), module_names.end(), pinned_module);
            module_sel = found == module_names.end() ? 0 : static_cast<std::size_t>(found - module_names.begin());
        }
        if (module_sel >= module_names.size()) {
            module_sel = 0;
        }
        if (!module_names.empty()) {
            pinned_module = module_names[module_sel];
            const auto& module = module_names[module_sel];
            for (const auto& function : db->functions) {
                if (function.module != module) {
                    continue;
                }
                if (accept(function)) {
                    visible.push_back(function.id);
                }
            }
        }
    }
    if (!visible.empty() && list_sel >= visible.size()) {
        list_sel = visible.size() - 1;
    }
    if (focus_id && screen != Screen::Priorities) {
        for (std::size_t index = 0; index < visible.size(); ++index) {
            if (visible[index] == *focus_id) {
                list_sel = index;
                break;
            }
        }
        focus_id.reset();
    }
}

std::string App::prompt_function_id() const {
    if (!batches.current().empty()) {
        return batches.current().front();
    }
    if (const auto* function = selected()) {
        return function->id;
    }
    return {};
}

std::string App::render_function_prompt(const std::string& id, const std::filesystem::path* context_cwd) {
    if (!db || id.empty()) {
        return {};
    }
    const auto* function = db->find_by_id(id);
    if (function == nullptr) {
        return {};
    }
    FunctionPrompt item;
    item.function = *function;
    if (cache) {
        auto detail = cache->load_function(client, function->module, function->name);
        if (detail && detail.value()) {
            item.detail = std::move(*detail.value());
        }
    }
    const auto project = project_config();
    auto opts = options();
    if (context_cwd != nullptr) {
        opts.context_cwd = *context_cwd;
    }
    const auto rendered = templates.render(templates.default_id(), project, item, opts);
    return rendered ? rendered.value() : rendered.message();
}

void App::rebuild_prompt() {
    rebuild();
    prompt_text = render_function_prompt(prompt_function_id());
}

bool App::function_locked_by_other(const std::string& id) const {
    const auto found = locked.find(id);
    if (found == locked.end()) {
        return false;
    }
    const std::string handle = session ? session->handle : std::string();
    return !lock_is_mine(found->second, handle.empty() ? nullptr : &handle);
}

void App::refresh_claims() {
    if (!db) {
        return;
    }
    const std::string* api = db->project && db->project->claims_api ? &*db->project->claims_api : nullptr;
    auto claims = load_claims(client, api);
    if (claims) {
        locked = merge_locked_map(db->functions, claims.value().first);
        claims_status = std::to_string(claims.value().first.size()) + (claims.value().second ? " live" : " offline");
        for (auto& slot : batches.slots) {
            std::erase_if(slot, [&](const std::string& id) { return function_locked_by_other(id); });
        }
    } else {
        claims_status = claims.message();
    }
}

void App::bind_checkout() {
    if (const auto value = product_env("LOCAL_REPO")) {
        const auto path = path_from_utf8(trim_copy(*value));
        std::error_code error;
        if (std::filesystem::is_directory(path, error)) {
            local_repo = path_to_utf8(path);
            return;
        }
    }
    if (initial_checkout) {
        local_repo = path_to_utf8(*initial_checkout);
        return;
    }
    if (source && source->kind == DataSourceKind::Path) {
        local_repo = path_to_utf8(checkout_for_atlas(path_from_utf8(source->text)));
        return;
    }
    if (const auto found = find_project_checkout()) {
        local_repo = path_to_utf8(*found);
        return;
    }
    std::error_code error;
    local_repo = path_to_utf8(std::filesystem::current_path(error));
}

bool App::load_explicit(const std::string* input, const std::string* repo, const std::string* branch,
                        const std::string* preferred_atlas_url) {
    LoadRequest request;
    request.input = input;
    request.repo = repo;
    request.branch = branch;
    request.preferred_atlas_url = preferred_atlas_url;
    auto loaded = load_lagoon_db(client, request);
    if (!loaded) {
        status = loaded.message();
        return false;
    }
    db = std::move(loaded.value().first);
    source = std::move(loaded.value().second);
    cache.reset();
    cache.emplace(details_base_from_source(*source));
    attempt_log_loaded = false;
    bind_checkout();
    refresh_claims();
    screen = Screen::Overview;
    status.clear();
    rebuild();
    return true;
}

void App::move_list(int delta) {
    rebuild();
    if (visible.empty()) {
        return;
    }
    const int next = static_cast<int>(list_sel) + delta;
    if (next < 0) {
        list_sel = visible.size() - 1;
    } else if (next >= static_cast<int>(visible.size())) {
        list_sel = 0;
    } else {
        list_sel = static_cast<std::size_t>(next);
    }
    detail_scroll = 0;
}

void App::toggle_batch() {
    const auto* function = selected();
    if (function == nullptr) {
        return;
    }
    if (function_locked_by_other(function->id)) {
        status = "Locked by " + locked.find(function->id)->second;
        return;
    }
    const auto [added, slot_number] = batches.toggle(function->id);
    if (!added) {
        status = "Removed from batch " + std::to_string(slot_number);
    } else {
        status = "Batched " + function->name + " · slot " + std::to_string(slot_number);
    }
    if (screen == Screen::Prompt) {
        prompt_scroll = 0;
        rebuild_prompt();
    }
}

void App::launch(AgentKind kind) {
    std::vector<std::string> ids;
    const auto non_empty = batches.non_empty_indices();
    if (!non_empty.empty()) {
        for (const std::size_t slot_index : non_empty) {
            ids.push_back(batches.slots[slot_index].front());
        }
    } else if (const auto* function = selected()) {
        ids.push_back(function->id);
    }
    if (ids.empty()) {
        status = "Nothing to send · select a function or press b to batch, then g / Shift+g on Prompt";
        return;
    }
    for (const auto& id : ids) {
        if (function_locked_by_other(id)) {
            status = "Locked by " + locked.find(id)->second;
            return;
        }
    }
    const std::string* override_bin = nullptr;
    std::optional<std::string> stored;
    if (kind == AgentKind::Grok) {
        stored = templates.config.grok_bin;
    } else if (kind == AgentKind::Codex) {
        stored = templates.config.codex_bin;
    } else if (kind == AgentKind::Claude) {
        stored = templates.config.claude_bin;
    } else if (kind == AgentKind::Cursor) {
        stored = templates.config.cursor_bin;
    } else if (kind == AgentKind::OpenCode) {
        stored = templates.config.opencode_bin;
    } else {
        stored = templates.config.antigravity_bin;
    }
    if (stored && !stored->empty()) {
        override_bin = &*stored;
    }
    const std::vector<std::string>* extra = &templates.config.grok_extra_args;
    if (kind == AgentKind::Codex) {
        extra = &templates.config.codex_extra_args;
    } else if (kind == AgentKind::Claude) {
        extra = &templates.config.claude_extra_args;
    } else if (kind == AgentKind::Cursor) {
        extra = &templates.config.cursor_extra_args;
    } else if (kind == AgentKind::OpenCode) {
        extra = &templates.config.opencode_extra_args;
    } else if (kind == AgentKind::Antigravity) {
        extra = &templates.config.antigravity_extra_args;
    }
    const std::string* profile_repo = local_repo ? &*local_repo : nullptr;
    const std::string* config_repo = templates.config.grok_default_repo ? &*templates.config.grok_default_repo : nullptr;
    const std::string* load_input = source ? &source->text : nullptr;
    const auto cwd = resolve_repo_cwd(profile_repo, config_repo, load_input, nullptr);
    TerminalHost host = TerminalHost::Auto;
    if (templates.config.grok_terminal) {
        if (const auto parsed = parse_terminal_host(*templates.config.grok_terminal)) {
            host = *parsed;
        }
    }
    GrokLaunchMode mode = GrokLaunchMode::Interactive;
    if (templates.config.grok_mode) {
        if (const auto parsed = parse_grok_launch_mode(*templates.config.grok_mode)) {
            mode = *parsed;
        }
    }

    const bool multi = ids.size() > 1;
    std::size_t opened = 0;
    std::string last_terminal;
    std::vector<std::string> errors;
    std::optional<std::string> clipboard_prompt;
    const auto project = project_config();
    const bool suppress_mcp = disable_mcp_enabled();
    for (std::size_t index = 0; index < ids.size(); ++index) {
        const auto* function = db ? db->find_by_id(ids[index]) : nullptr;
        if (function == nullptr) {
            errors.push_back(ids[index] + ": not found");
            continue;
        }
        const std::string tag = "batch" + std::to_string(index + 1);
        LaunchOptions launch_opts;
        launch_opts.agent = kind;
        launch_opts.bin_override = override_bin;
        launch_opts.repo_cwd = cwd;
        launch_opts.extra_args = *extra;
        launch_opts.terminal = host;
        launch_opts.grok_mode = mode;
        launch_opts.handoff_tag = multi ? &tag : nullptr;
        launch_opts.project = project;
        launch_opts.function = *function;
        launch_opts.disable_mcp = suppress_mcp;
        std::string last_rendered;
        const std::string function_id = function->id;
        launch_opts.render_prompt = [&, function_id](const std::filesystem::path& effective_cwd) {
            last_rendered = render_function_prompt(function_id, &effective_cwd);
            return last_rendered;
        };
        if (!cwd) {
            last_rendered = render_function_prompt(function_id);
            launch_opts.prompt = last_rendered;
            launch_opts.render_prompt = nullptr;
        }
        auto report = launch_agent_with_options(launch_opts);
        if (report) {
            if ((!clipboard_prompt || ids[index] == prompt_function_id()) && !last_rendered.empty()) {
                clipboard_prompt = last_rendered;
            }
            ++opened;
            last_terminal = report.value().terminal;
        } else {
            errors.push_back(function->name + ": " + report.message());
        }
    }
    if (clipboard_prompt) {
        (void)copy_text(*clipboard_prompt);
    }
    rebuild_prompt();
    if (opened == 0) {
        status = std::string(agent_label(kind)) + " launch failed · " + join_strings(errors, " · ");
    } else if (multi) {
        status = std::string(agent_label(kind)) + " · " + std::to_string(opened) + "/" + std::to_string(ids.size()) + " chats · " + last_terminal;
        if (!errors.empty()) {
            status += " · failed: " + join_strings(errors, "; ");
        }
    } else {
        status = std::string(agent_label(kind)) + " · " + last_terminal;
    }
}

void App::claim_ids(const std::vector<std::string>& ids) {
    if (!db || !db->project || !db->project->claims_api || !session) {
        status = "Claims need a session and project.claimsApi";
        return;
    }
    ClaimsClient api(client, *db->project->claims_api);
    int locked_count = 0;
    for (const auto& id : ids) {
        const auto* function = db->find_by_id(id);
        if (function == nullptr) {
            continue;
        }
        const std::string note = "lagoon tui";
        auto response = api.try_lock(*session, function->module, function->addr, function->addr + function->size, &note);
        if (response) {
            ++locked_count;
        }
    }
    refresh_claims();
    status = "Claimed " + std::to_string(locked_count) + " function(s)";
}

void App::on_key(const Key& key) {
    const char lower = key.ch >= 'A' && key.ch <= 'Z' ? static_cast<char>(key.ch - 'A' + 'a') : key.ch;
    if (key.ctrl && (lower == 'c' || lower == 'q')) {
        quit = true;
        return;
    }
    if (help) {
        if (key.code == Key::Code::Esc || key.code == Key::Code::Enter || lower == '?' || lower == 'q') {
            help = false;
            status = lower == 'q' ? "Help closed · press q again to quit" : "Help closed";
        }
        return;
    }
    if (agent_picker) {
        if (key.code == Key::Code::Esc || lower == 'q') {
            agent_picker = false;
            status = "Agent picker closed";
        } else if (key.code == Key::Code::Up || lower == 'k') {
            agent_sel = agent_sel == 0 ? agent_kind_count - 1 : agent_sel - 1;
        } else if (key.code == Key::Code::Down || lower == 'j') {
            agent_sel = (agent_sel + 1) % agent_kind_count;
        } else if (lower >= '1' && static_cast<std::size_t>(lower - '1') < agent_kind_count) {
            agent_sel = static_cast<std::size_t>(lower - '1');
        } else if (lower == 'd' || key.ch == '*') {
            const auto id = agent_id(agent_kinds[agent_sel]);
            if (templates.set_default_agent(id)) {
                status = std::string("Default agent ") + id;
            }
        } else if (key.code == Key::Code::Enter) {
            const auto kind = agent_kinds[agent_sel];
            agent_picker = false;
            launch(kind);
        }
        return;
    }
    auto edit_key = [&](std::string& buffer, bool& active, auto commit) {
        if (key.code == Key::Code::Esc) {
            active = false;
            status = "Edit cancelled";
        } else if (key.code == Key::Code::Enter) {
            active = false;
            commit();
        } else if (key.code == Key::Code::Backspace && !buffer.empty()) {
            buffer.pop_back();
        } else if (key.code == Key::Code::Char && !key.ctrl) {
            buffer.push_back(key.ch);
        }
    };
    if (searching) {
        edit_key(search, searching, [&] { status = search.empty() ? "Search cleared" : "Filter: " + search; });
        if (key.code == Key::Code::Esc) {
            search.clear();
        }
        rebuild();
        return;
    }
    if (quick_edit) {
        if (!quick) {
            quick = "";
        }
        edit_key(*quick, quick_edit, [&] {
            if (quick && trim_copy(*quick).empty()) {
                quick.reset();
            }
            rebuild_prompt();
            status = "Quick addition updated";
        });
        return;
    }
    if (lower == '?') {
        help = true;
        return;
    }
    if (lower == 'q') {
        quit = true;
        return;
    }
    if (key.code == Key::Code::Esc) {
        if (screen != Screen::Overview) {
            screen = Screen::Overview;
        }
        status.clear();
        rebuild();
        return;
    }
    if (key.code == Key::Code::Tab || key.code == Key::Code::BackTab) {
        int index = -1;
        for (int i = 0; i < loaded_screen_count; ++i) {
            if (loaded_screens[i] == screen) {
                index = i;
            }
        }
        if (index < 0) {
            index = key.code == Key::Code::Tab ? 0 : loaded_screen_count - 1;
        } else {
            index = key.code == Key::Code::Tab ? (index + 1) % loaded_screen_count : (index + loaded_screen_count - 1) % loaded_screen_count;
        }
        screen = loaded_screens[index];
        if (screen == Screen::Prompt) {
            rebuild_prompt();
        } else {
            rebuild();
        }
        status.clear();
        return;
    }
    if (lower == '1') {
        screen = Screen::Overview;
        status.clear();
        rebuild();
        return;
    }
    if (lower == '2') {
        screen = Screen::Priorities;
        status.clear();
        rebuild();
        return;
    }
    if (lower == '3') {
        screen = Screen::Prompt;
        status.clear();
        rebuild_prompt();
        return;
    }
    if (lower == '4') {
        screen = Screen::Claims;
        status.clear();
        return;
    }
    if (key.ch == '/') {
        searching = true;
        screen = Screen::Overview;
        status = "Search";
        return;
    }
    if (lower == 'c' && !key.shift) {
        if (prompt_function_id().empty()) {
            status = "Nothing to copy · select a function or press b to batch";
            return;
        }
        rebuild_prompt();
        auto copied = copy_text(prompt_text);
        status = copied ? "Copied prompt" : copied.message();
        return;
    }
    if (lower == 'g' && screen == Screen::Prompt) {
        if (key.shift || key.ch == 'G') {
            agent_picker = true;
            status = "Agent · j/k enter · d default";
        } else {
            AgentKind kind = AgentKind::Grok;
            if (templates.config.default_agent) {
                if (const auto parsed = parse_agent_kind(*templates.config.default_agent)) {
                    kind = *parsed;
                }
            }
            launch(kind);
        }
        return;
    }
    if (key.ch == ',' || key.ch == '<') {
        const auto slot_number = batches.prev();
        status = "Batch slot " + std::to_string(slot_number);
        if (screen == Screen::Prompt) {
            prompt_scroll = 0;
            rebuild_prompt();
        }
        return;
    }
    if (key.ch == '.' || key.ch == '>') {
        const auto slot_number = batches.next();
        status = "Batch slot " + std::to_string(slot_number);
        if (screen == Screen::Prompt) {
            prompt_scroll = 0;
            rebuild_prompt();
        }
        return;
    }
    if (key.ch == '+' || key.ch == '=') {
        const auto slot_number = batches.open_new();
        status = "New batch slot " + std::to_string(slot_number);
        if (screen == Screen::Prompt) {
            prompt_scroll = 0;
            rebuild_prompt();
        }
        return;
    }
    if (lower == 'l' && key.shift) {
        if (const auto* function = selected()) {
            claim_ids({function->id});
        }
        return;
    }
    if (lower == 'a' && key.shift && screen != Screen::Prompt) {
        std::vector<std::string> ids;
        for (const auto& slot : batches.slots) {
            ids.insert(ids.end(), slot.begin(), slot.end());
        }
        if (ids.empty()) {
            if (const auto* function = selected()) {
                ids.push_back(function->id);
            }
        }
        claim_ids(ids);
        return;
    }
    if ((lower == 'b' && key.shift) || (key.code == Key::Code::Backspace && key.shift)) {
        batches.clear_all();
        status = "Batches cleared";
        if (screen == Screen::Prompt) {
            prompt_scroll = 0;
            rebuild_prompt();
        }
        return;
    }
    if (lower == 'b' && !key.shift) {
        toggle_batch();
        return;
    }
    if (lower == 'u') {
        if (source) {
            LoadRequest request;
            request.input = &source->text;
            request.fresh = true;
            auto loaded = load_lagoon_db(client, request);
            if (loaded) {
                db = std::move(loaded.value().first);
                source = std::move(loaded.value().second);
                cache.reset();
                cache.emplace(details_base_from_source(*source));
                refresh_claims();
                if (screen == Screen::Prompt) {
                    rebuild_prompt();
                } else {
                    rebuild();
                }
                status = "Updated atlas";
            } else {
                status = loaded.message();
            }
        }
        return;
    }
    if (lower == 'r' && !key.shift) {
        refresh_claims();
        rebuild();
        status = "Claims refreshed · " + claims_status;
        return;
    }
    if (screen == Screen::Claims && lower == 'i') {
        if (db && db->project && db->project->claims_api) {
            ClaimsClient api(client, *db->project->claims_api);
            auto exchanged = session_from_gh_cli(api);
            if (exchanged) {
                session = exchanged.value();
                (void)save_auth(*session, &*db->project->claims_api, {});
                status = "Signed in as " + session->handle;
            } else {
                status = exchanged.message();
            }
        } else {
            status = "No claimsApi";
        }
        return;
    }
    if (screen == Screen::Claims && lower == 'o') {
        (void)clear_saved_auth();
        session.reset();
        status = "Signed out";
        return;
    }
    if (screen == Screen::Claims && (lower == 'y' || lower == 'x') && session && db && db->project && db->project->claims_api) {
        ClaimsClient api(client, *db->project->claims_api);
        const auto mine = load_my_claims();
        int count = 0;
        for (const auto& claim : mine) {
            auto response = lower == 'y' ? api.renew(*session, claim.id) : api.release(*session, claim.id);
            if (response) {
                ++count;
            }
        }
        status = (lower == 'y' ? "Renewed " : "Released ") + std::to_string(count);
        return;
    }
    if (screen == Screen::Priorities && lower == 'n' && !key.shift) {
        priority = cycle_priority_mode(priority);
        status = std::string("Priority: ") + priority_mode_label(priority);
        rebuild();
        return;
    }
    if (screen == Screen::Overview && lower == 'm' && !key.shift) {
        match_filter = match_filter == MatchFilter::All ? MatchFilter::Unmatched : match_filter == MatchFilter::Unmatched ? MatchFilter::Matched : MatchFilter::All;
        status = match_filter == MatchFilter::All ? "Filter all" : match_filter == MatchFilter::Unmatched ? "Filter unmatched" : "Filter matched";
        rebuild();
        return;
    }
    if (screen == Screen::Overview && lower == 's' && !key.shift) {
        module_sort = cycle_module_sort(module_sort);
        status = std::string("Module sort ") + module_sort_label(module_sort);
        rebuild();
        return;
    }
    if (key.code == Key::Code::Up) {
        move_list(-1);
        return;
    }
    if (key.code == Key::Code::Down) {
        move_list(1);
        return;
    }
    if (lower == 'a' && !key.shift && screen == Screen::Prompt) {
        quick_edit = true;
        if (!quick) {
            quick = "";
        }
        status = "Quick addition";
        return;
    }
    if (lower == 'd' && !key.shift && screen == Screen::Prompt) {
        near_miss = !near_miss;
        rebuild_prompt();
        status = near_miss ? "Near-miss drafts on" : "Near-miss drafts off";
        return;
    }
    if (lower == 'h' && !key.shift && screen == Screen::Prompt) {
        decompiler = !decompiler;
        rebuild_prompt();
        status = decompiler ? "Decompiler drafts on" : "Decompiler drafts off";
        return;
    }
    if (screen == Screen::Overview && key.code == Key::Code::Left) {
        if (module_sel > 0) {
            --module_sel;
            if (module_sel < module_names.size()) {
                pinned_module = module_names[module_sel];
            }
            list_sel = 0;
            list_scroll = 0;
            detail_scroll = 0;
        }
        rebuild();
        return;
    }
    if (screen == Screen::Overview && key.code == Key::Code::Right) {
        if (module_sel + 1 < module_names.size()) {
            ++module_sel;
            pinned_module = module_names[module_sel];
            list_sel = 0;
            list_scroll = 0;
            detail_scroll = 0;
        }
        rebuild();
        return;
    }
    if (key.code == Key::Code::Enter && screen == Screen::Priorities) {
        if (const auto* function = selected()) {
            focus_id = function->id;
            pinned_module = function->module;
        }
        screen = Screen::Overview;
        detail_scroll = 0;
        status.clear();
        rebuild();
        return;
    }
    if (screen == Screen::Prompt && !searching && !quick_edit && (key.code == Key::Code::Up || lower == 'k')) {
        prompt_scroll = std::max(0, prompt_scroll - 1);
        return;
    }
    if (screen == Screen::Prompt && !searching && !quick_edit && (key.code == Key::Code::Down || lower == 'j')) {
        ++prompt_scroll;
        return;
    }
    if (screen == Screen::Prompt && lower == 't') {
        const int delta = key.shift ? -1 : 1;
        const auto id = templates.cycle_id(templates.default_id(), delta);
        if (templates.set_default(id)) {
            status = "Template " + id;
            rebuild_prompt();
        }
        return;
    }
    if (screen == Screen::Prompt && lower == 'n') {
        auto created = templates.create_from_builtin("my-copy", nullptr);
        status = created ? "Created " + path_to_utf8(created.value()) : created.message();
        templates.reload();
        return;
    }
    if (screen == Screen::Prompt && lower == 'e') {
        auto path = templates.editable_path(templates.default_id());
        if (!path) {
            status = path.message();
            return;
        }
        auto opened = open_in_editor(path.value());
        templates.reload();
        status = opened ? "Edited template" : opened.message();
        return;
    }
    if (screen == Screen::Prompt && key.code == Key::Code::PageUp) {
        prompt_scroll = std::max(0, prompt_scroll - 8);
        return;
    }
    if (screen == Screen::Prompt && key.code == Key::Code::PageDown) {
        prompt_scroll += 8;
        return;
    }
    if (key.code == Key::Code::PageUp || key.ch == '[') {
        detail_scroll = std::max(0, detail_scroll - 5);
        return;
    }
    if (key.code == Key::Code::PageDown || key.ch == ']') {
        detail_scroll += 5;
        return;
    }
}

std::vector<std::string> provenance_lines(const ChaosFunction& function) {
    if (!function.matched) {
        return {};
    }
    if (!function.match_provenance) {
        return {"matched via: ⚠ MISSING (requires human or AI provenance)"};
    }
    if (!function.match_provenance->is_complete()) {
        return {"matched via: ⚠ INCOMPLETE · " + function.match_provenance->summary() + "  (AI needs model + reasoning + harness)"};
    }
    return {"matched via: " + function.match_provenance->summary()};
}

#include "tui_frame.inc"

}  // namespace

int run_tui(const std::string* input, const std::string* repo, const std::string* branch,
            const std::string* preferred_atlas_url, const std::filesystem::path* checkout) {
    auto client = build_client();
    if (!client) {
        fmt::print(stderr, "{}\n", client.message());
        return 1;
    }
    App app;
    app.client = std::move(client.value());
    if (checkout != nullptr) {
        app.initial_checkout = *checkout;
    }
    if (app.session) {
        app.claims_status = app.session->handle;
    }
    if (!app.load_explicit(input, repo, branch, preferred_atlas_url)) {
        fmt::print(stderr, "{}\n", app.status);
        return 1;
    }
    Terminal terminal;
    if (!terminal.ok()) {
        fmt::print(stderr, "lagoon tui needs an interactive terminal\n");
        return 1;
    }
    while (!app.quit) {
        terminal.refresh_size();
        terminal.present(app.frame(terminal.rows(), terminal.cols()));
        const Key key = terminal.read_key();
        if (key.code == Key::Code::Resize) {
            continue;
        }
        app.on_key(key);
    }
    return 0;
}

}  // namespace chaos
