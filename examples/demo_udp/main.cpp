/// @file main.cpp
/// @brief Demo UDP sensor network: 3 sensor nodes + 1 decision node + 1 analysis node.
///
/// Usage:
///   demo_udp sensor <id> [--type temp|hum|cam] [--rate N] [--group IP] [--port N]
///   demo_udp decision [--group IP] [--port N]
///   demo_udp analysis [--group IP] [--port N]
///   demo_udp all      (runs 3 sensors + 1 decision + 1 analysis in one process)

#include "analysis_node.hpp"
#include "decision_node.hpp"
#include "sensor_node.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

static demo::sensor_node*   g_sensors[3]{};
static demo::decision_node* g_decision{};
static demo::analysis_node* g_analysis{};

static void signal_handler(int) {
    for (auto* s : g_sensors) if (s) s->stop();
    if (g_decision) g_decision->stop();
    if (g_analysis) g_analysis->stop();
}

// ── CLI parsing helpers ─────────────────────────────────────────────────────

static const char* get_arg(int argc, char** argv, const char* flag, const char* def) {
    for (int i = 1; i < argc - 1; ++i)
        if (std::strcmp(argv[i], flag) == 0) return argv[i + 1];
    return def;
}

static bool has_flag(int argc, char** argv, const char* flag) {
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], flag) == 0) return true;
    return false;
}

static demo::sensor_type parse_type(const char* s) {
    if (std::strcmp(s, "hum") == 0 || std::strcmp(s, "humidity") == 0)
        return demo::sensor_type::humidity;
    if (std::strcmp(s, "cam") == 0 || std::strcmp(s, "camera") == 0)
        return demo::sensor_type::camera;
    return demo::sensor_type::temperature;
}

// ── Modes ───────────────────────────────────────────────────────────────────

static int run_sensor(int argc, char** argv) {
    int id = std::atoi(argv[2]);
    if (id < 0 || id > 7) { std::fprintf(stderr, "sensor id must be 0-7\n"); return 1; }

    demo::sensor_config cfg;
    cfg.node_id      = static_cast<uint8_t>(id);
    cfg.type         = parse_type(get_arg(argc, argv, "--type", "temp"));
    cfg.mcast_group  = get_arg(argc, argv, "--group", "224.1.1.1");
    cfg.mcast_port   = static_cast<uint16_t>(std::atoi(get_arg(argc, argv, "--port", "6000")));
    cfg.feedback_port= static_cast<uint16_t>(6001 + id);
    cfg.initial_rate = std::atof(get_arg(argc, argv, "--rate", "100"));

    demo::sensor_node node(cfg);
    g_sensors[0] = &node;
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);
    return node.run();
}

static int run_decision(int argc, char** argv) {
    demo::decision_config cfg;
    cfg.mcast_group     = get_arg(argc, argv, "--group", "224.1.1.1");
    cfg.mcast_port      = static_cast<uint16_t>(std::atoi(get_arg(argc, argv, "--port", "6000")));
    cfg.ack_interval_ms = static_cast<uint16_t>(std::atoi(get_arg(argc, argv, "--ack-interval", "500")));
    cfg.nack_timeout_ms = static_cast<uint16_t>(std::atoi(get_arg(argc, argv, "--nack-timeout", "200")));

    demo::decision_node node(cfg);
    g_decision = &node;
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);
    return node.run();
}

static int run_analysis(int argc, char** argv) {
    demo::analysis_config cfg;
    cfg.mcast_group = get_arg(argc, argv, "--group", "224.1.1.1");
    cfg.mcast_port  = static_cast<uint16_t>(std::atoi(get_arg(argc, argv, "--port", "6000")));

    demo::analysis_node node(cfg);
    g_analysis = &node;
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    // Log detections and snapshots
    node.on_detection([](const demo::detection_report& r) {
        std::fprintf(stderr, "analysis: sensor %u: %u detections, %u plates\n",
                     r.sensor_id, r.num_detections, r.num_plates);
    });
    node.on_snapshot([](const demo::snapshot_data& sd) {
        std::fprintf(stderr, "analysis: snapshot id=%u complete (%ux%u, %u bytes)\n",
                     sd.request_id, sd.width, sd.height, sd.total_bytes);
    });

    return node.run();
}

static int run_all(int argc, char** argv) {
    const char* group = get_arg(argc, argv, "--group", "224.1.1.1");
    uint16_t port = static_cast<uint16_t>(std::atoi(get_arg(argc, argv, "--port", "6000")));
    double rate = std::atof(get_arg(argc, argv, "--rate", "50"));

    // Create sensor configs
    demo::sensor_config s0{0, demo::sensor_type::temperature, group, port, 6001, rate};
    demo::sensor_config s1{1, demo::sensor_type::humidity,    group, port, 6002, rate};
    demo::sensor_config s2{2, demo::sensor_type::camera,      group, port, 6003, rate};

    demo::sensor_node   sensor0(s0), sensor1(s1), sensor2(s2);
    demo::decision_config dc{group, port, 500, 200, 8};
    demo::decision_node decision(dc);
    demo::analysis_config ac{group, port, 8};
    demo::analysis_node analysis(ac);

    g_sensors[0] = &sensor0;
    g_sensors[1] = &sensor1;
    g_sensors[2] = &sensor2;
    g_decision   = &decision;
    g_analysis   = &analysis;

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    // Run each node in its own thread
    std::vector<std::thread> threads;
    threads.emplace_back([&] { decision.run(); });
    threads.emplace_back([&] { analysis.run(); });
    threads.emplace_back([&] { sensor0.run(); });
    threads.emplace_back([&] { sensor1.run(); });
    threads.emplace_back([&] { sensor2.run(); });

    std::fprintf(stderr, "\n=== Demo running: 3 sensors + 1 decision + 1 analysis node ===\n");
    std::fprintf(stderr, "    Press Ctrl+C to stop.\n\n");

    for (auto& t : threads) t.join();

    // Print summary
    std::fprintf(stderr, "\n=== Summary ===\n");
    for (int i = 0; i < 3; ++i) {
        auto& ss = decision.get_sensor(static_cast<uint8_t>(i));
        std::fprintf(stderr, "  sensor %d: %u data, %u triggers, %u NACKs\n",
                     i, ss.data_count, ss.trigger_count, ss.nack_count);
    }

    return 0;
}

// ── Usage ───────────────────────────────────────────────────────────────────

static void usage(const char* prog) {
    std::fprintf(stderr,
        "Usage:\n"
        "  %s sensor <id> [--type temp|hum|cam] [--rate N] [--group IP] [--port N]\n"
        "  %s decision [--group IP] [--port N] [--ack-interval ms] [--nack-timeout ms]\n"
        "  %s analysis [--group IP] [--port N]\n"
        "  %s all [--group IP] [--port N] [--rate N]\n",
        prog, prog, prog, prog);
}

int main(int argc, char** argv) {
    if (argc < 2) { usage(argv[0]); return 1; }

    if (std::strcmp(argv[1], "sensor") == 0 && argc >= 3)
        return run_sensor(argc, argv);
    if (std::strcmp(argv[1], "decision") == 0)
        return run_decision(argc, argv);
    if (std::strcmp(argv[1], "analysis") == 0)
        return run_analysis(argc, argv);
    if (std::strcmp(argv[1], "all") == 0)
        return run_all(argc, argv);

    if (has_flag(argc, argv, "--help") || has_flag(argc, argv, "-h")) {
        usage(argv[0]);
        return 0;
    }

    std::fprintf(stderr, "Unknown mode: %s\n", argv[1]);
    usage(argv[0]);
    return 1;
}
