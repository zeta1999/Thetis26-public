#pragma once

/// @file zone.hpp
/// @brief Trigger zone management: store polygon zones, evaluate detections.
///
/// Each sensor can hold up to 16 zones defined by the analysis node.
/// On each camera frame, detection bounding box centers are tested
/// against all active zone polygons using ray-casting point-in-polygon.

#include "protocol.hpp"

#include <array>
#include <cstdint>
#include <cstdio>

namespace demo {

/// A single trigger zone polygon.
struct trigger_zone {
    bool     active{false};
    uint8_t  zone_id{0};
    uint8_t  trigger_class{0};   // detect_class (0=person, 1=vehicle, 2=plate)
    uint8_t  num_vertices{0};
    uint16_t pre_seconds_x10{0};
    uint16_t post_seconds_x10{0};
    uint16_t vx[kMaxZoneVertices]{};
    uint16_t vy[kMaxZoneVertices]{};
};

/// Result of evaluating a detection against zones.
struct zone_hit {
    uint8_t zone_id;
    uint8_t detect_class;
    uint8_t confidence;
};

inline constexpr std::size_t kMaxZones = 16;

/// Zone manager: stores zones, evaluates detections against them.
class zone_manager {
public:
    /// Define a zone from a deserialized zone_define_payload + vertex arrays.
    void define(const zone_define_payload& zp,
                const uint16_t* vx, const uint16_t* vy) {
        if (zp.zone_id >= kMaxZones) return;
        auto& z = zones_[zp.zone_id];
        z.active        = true;
        z.zone_id       = zp.zone_id;
        z.trigger_class = zp.trigger_class;
        z.num_vertices  = zp.num_vertices;
        z.pre_seconds_x10  = zp.pre_seconds_x10;
        z.post_seconds_x10 = zp.post_seconds_x10;
        for (uint8_t i = 0; i < zp.num_vertices; ++i) {
            z.vx[i] = vx[i];
            z.vy[i] = vy[i];
        }
        std::fprintf(stderr, "zone: defined zone %u (%u vertices, class=%u, pre=%.1fs, post=%.1fs)\n",
                     zp.zone_id, zp.num_vertices, zp.trigger_class,
                     zp.pre_seconds_x10 / 10.0, zp.post_seconds_x10 / 10.0);
    }

    /// Clear a specific zone, or all zones (zone_id=0xFF).
    void clear(uint8_t zone_id) {
        if (zone_id == 0xFF) {
            for (auto& z : zones_) z.active = false;
            std::fprintf(stderr, "zone: cleared all zones\n");
        } else if (zone_id < kMaxZones) {
            zones_[zone_id].active = false;
            std::fprintf(stderr, "zone: cleared zone %u\n", zone_id);
        }
    }

    /// Evaluate a single detection against all active zones.
    /// Returns the number of zone hits written to hits[] (up to max_hits).
    int evaluate(const detection_entry& det, zone_hit* hits, int max_hits) const {
        int n = 0;
        for (const auto& z : zones_) {
            if (!z.active) continue;
            if (n >= max_hits) break;

            // Check trigger class filter: 0xFF/any matches all
            if (z.trigger_class != 0xFF &&
                z.trigger_class != det.class_id) continue;

            if (point_in_polygon(det.cx, det.cy,
                                 z.vx, z.vy,
                                 static_cast<int>(z.num_vertices))) {
                hits[n].zone_id      = z.zone_id;
                hits[n].detect_class = det.class_id;
                hits[n].confidence   = det.confidence;
                ++n;
            }
        }
        return n;
    }

    /// Check if any zones are defined.
    bool has_zones() const {
        for (const auto& z : zones_)
            if (z.active) return true;
        return false;
    }

    /// Get zone for pre/post timing.
    const trigger_zone& get(uint8_t zone_id) const { return zones_[zone_id]; }

private:
    std::array<trigger_zone, kMaxZones> zones_{};
};

} // namespace demo
