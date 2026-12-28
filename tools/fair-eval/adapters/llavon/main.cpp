// Headless Llavon 0.14.0 host. Input is one Daqian key sequence per line.
#include <llavon_ime/llavon_ime.h>
#include <CoreFoundation/CoreFoundation.h>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <dispatch/dispatch.h>

using namespace std::chrono;
static std::string output;

static void commit(void*, lv_context_id, const uint16_t* text, size_t length) {
    auto value = CFStringCreateWithCharacters(nullptr, text, length);
    std::string bytes(4 * length + 1, 0);
    if (!CFStringGetCString(value, bytes.data(), bytes.size(), kCFStringEncodingUTF8)) std::abort();
    output += bytes.c_str();
    CFRelease(value);
}

static void pump(double seconds) {
    auto end = steady_clock::now() + duration<double>(seconds);
    while (steady_clock::now() < end)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, duration<double>(end - steady_clock::now()).count(), false);
}

int main(int argc, char** argv) {
    if (argc != 5) return 2;
    lv_engine_options options;
    lv_engine_options_init(&options);
    std::string table = std::string(argv[1]) + "/bopomofo_char.json";
    options.config_json = "{}";  // Ignore settings from existing Llavon installations.
    options.tables_dir = argv[1];
    options.table_path = table.c_str();
    options.service_path = argv[2];
    options.model_path = argv[3];
    options.socket_path = argv[4];
    options.phrase_overrides_path = "/dev/null";
    options.auto_start_service = 1;
    options.enable_accessibility = 0;
    lv_host host{};
    host.post = [](void*, void (*body)(void*), void* arg) {
        dispatch_async_f(dispatch_get_main_queue(), arg, body);
    };
    host.commit = commit;
    lv_engine* engine = nullptr;
    if (lv_engine_create(&options, &host, &engine)) return 1;
    lv_engine_attach(engine, 1);
    lv_engine_activate(engine, 1);

    std::string keys;
    for (int row = 0; ; ++row) {
        if (!row) keys = "su3cl3";
        else if (!std::getline(std::cin, keys)) break;
        lv_engine_reset(engine, 1, LV_RESET_EXPLICIT, 1);
        lv_engine_clear_context_text(engine, 1);
        output.clear();
        double ms = 0;
        auto send = [&](uint32_t sym) {
            lv_key key{};
            key.sym = sym;
            auto start = steady_clock::now();
            int consumed = lv_engine_key_event(engine, 1, &key);
            ms += duration<double, std::milli>(steady_clock::now() - start).count();
            if (!consumed && sym < 128) output += static_cast<char>(sym);
        };
        for (unsigned char key : keys) send(key);
        if (!row) pump(15);
        // Return is deferred by Llavon until all pending predictions finish.
        send(0xff0d);
        auto deadline = steady_clock::now() + seconds(10);
        while (lv_engine_render(engine, 1)->composition_empty == 0) {
            if (steady_clock::now() >= deadline) return 4;
            pump(0.002);
        }
        lv_engine_reset(engine, 1, LV_RESET_FOCUS_OUT, 1);
        if (output.empty()) return 3;
        if (!row) continue;
        std::cout << ms << '\t' << output << std::endl;
    }
    lv_engine_destroy(engine);
}
