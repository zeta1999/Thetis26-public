#!/usr/bin/env python3
"""
Generate AI agent zone suggestions from a camera snapshot.

Takes a JPEG image from a Thetis sensor node and produces a structured
prompt + report that can be fed to an AI agent (e.g., Claude) to
generate zone polygon definitions for the sensor.

Usage:
    # Generate prompt for AI agent (prints to stdout)
    python tools/zone_from_snapshot.py snapshot.jpg

    # With detection report JSON (from analysis_node::generate_ai_report)
    python tools/zone_from_snapshot.py snapshot.jpg --report report.json

    # Generate example zone JSON (for manual testing without AI)
    python tools/zone_from_snapshot.py --example

    # Parse AI response and output wire-format zone commands
    python tools/zone_from_snapshot.py --parse-zones zones.json

Workflow:
    1. Analysis node requests snapshot from sensor (snapshot_request)
    2. Sensor responds with JPEG photo (snapshot_response)
    3. This script generates a prompt from the photo + detection data
    4. Operator feeds prompt + photo to AI agent
    5. AI agent returns zone definitions as JSON
    6. This script validates zones and outputs wire-format commands
"""

import argparse
import base64
import json
import os
import sys
from pathlib import Path


ZONE_PROMPT_TEMPLATE = """You are analyzing a security camera image from a Thetis sensor node.

## Task

Look at the attached camera image and generate trigger zone polygons for
security monitoring. Each zone is a polygon region in the image where
detections of specific classes (person, vehicle, plate) should fire alerts.

## Detection Data

{detection_data}

## Zone Format

Return a JSON array of zone objects. Each zone:

```json
{{
  "zone_id": 0,
  "trigger_class": 0,
  "vertices": [{{"x": 100, "y": 200}}, {{"x": 400, "y": 200}}, {{"x": 400, "y": 400}}, {{"x": 100, "y": 400}}],
  "pre_seconds": 5.0,
  "post_seconds": 3.0,
  "description": "Entrance area - trigger on person"
}}
```

Fields:
- zone_id: 0-15 (unique per zone)
- trigger_class: 0=person, 1=vehicle, 2=plate, 255=any
- vertices: polygon vertices in pixel coordinates (640x480 frame)
- pre_seconds: seconds of video buffer to keep before trigger
- post_seconds: seconds of video buffer to keep after trigger
- description: human-readable purpose

## Guidelines

1. Create zones for important areas: entrances, parking spots, walkways
2. Avoid overlapping zones unless monitoring different classes
3. Use 4-8 vertices per zone (rectangles are fine for simple areas)
4. Set appropriate trigger classes (person for walkways, vehicle for roads)
5. Adjust pre/post buffer based on zone purpose (longer for entrances)
6. Maximum 16 zones total

Return ONLY the JSON array, no other text.
"""


def generate_prompt(image_path, report_path=None):
    """Generate the AI agent prompt from an image and optional report."""
    if not os.path.exists(image_path):
        print(f"Error: image not found: {image_path}", file=sys.stderr)
        sys.exit(1)

    detection_data = "No detection data available. Analyze the image visually."
    if report_path and os.path.exists(report_path):
        with open(report_path) as f:
            report = json.load(f)
        detection_data = json.dumps(report, indent=2)

    prompt = ZONE_PROMPT_TEMPLATE.format(detection_data=detection_data)

    # Output the prompt
    print(prompt)

    # Also output base64 image for API usage
    with open(image_path, "rb") as f:
        img_data = f.read()

    print("\n---\n")
    print("## Image (base64, for API usage)")
    print(f"Content-Type: image/jpeg")
    print(f"Size: {len(img_data)} bytes")
    print(f"Base64 ({len(img_data)} bytes):")
    print(base64.b64encode(img_data).decode("ascii")[:200] + "...")
    print(f"\nFull base64 saved to: {image_path}.b64")

    with open(image_path + ".b64", "w") as f:
        f.write(base64.b64encode(img_data).decode("ascii"))


def print_example():
    """Print example zone JSON for testing."""
    example = [
        {
            "zone_id": 0,
            "trigger_class": 0,
            "vertices": [
                {"x": 50, "y": 100}, {"x": 300, "y": 100},
                {"x": 300, "y": 400}, {"x": 50, "y": 400}
            ],
            "pre_seconds": 5.0,
            "post_seconds": 3.0,
            "description": "Left entrance - trigger on person"
        },
        {
            "zone_id": 1,
            "trigger_class": 1,
            "vertices": [
                {"x": 200, "y": 300}, {"x": 600, "y": 300},
                {"x": 600, "y": 470}, {"x": 200, "y": 470}
            ],
            "pre_seconds": 3.0,
            "post_seconds": 5.0,
            "description": "Parking area - trigger on vehicle"
        },
        {
            "zone_id": 2,
            "trigger_class": 255,
            "vertices": [
                {"x": 400, "y": 50}, {"x": 620, "y": 50},
                {"x": 620, "y": 250}, {"x": 400, "y": 250}
            ],
            "pre_seconds": 10.0,
            "post_seconds": 5.0,
            "description": "Restricted area - trigger on any"
        }
    ]
    print(json.dumps(example, indent=2))


def validate_zones(zones):
    """Validate zone definitions, return list of errors."""
    errors = []
    seen_ids = set()

    if not isinstance(zones, list):
        return ["Root must be a JSON array"]

    for i, zone in enumerate(zones):
        prefix = f"zone[{i}]"
        if not isinstance(zone, dict):
            errors.append(f"{prefix}: must be an object")
            continue

        # zone_id
        zid = zone.get("zone_id")
        if zid is None:
            errors.append(f"{prefix}: missing zone_id")
        elif not isinstance(zid, int) or zid < 0 or zid > 15:
            errors.append(f"{prefix}: zone_id must be 0-15")
        elif zid in seen_ids:
            errors.append(f"{prefix}: duplicate zone_id {zid}")
        else:
            seen_ids.add(zid)

        # trigger_class
        tc = zone.get("trigger_class")
        if tc is None:
            errors.append(f"{prefix}: missing trigger_class")
        elif tc not in (0, 1, 2, 255):
            errors.append(f"{prefix}: trigger_class must be 0, 1, 2, or 255")

        # vertices
        verts = zone.get("vertices", [])
        if len(verts) < 3:
            errors.append(f"{prefix}: need at least 3 vertices")
        elif len(verts) > 16:
            errors.append(f"{prefix}: max 16 vertices")
        for j, v in enumerate(verts):
            if not isinstance(v, dict) or "x" not in v or "y" not in v:
                errors.append(f"{prefix}.vertices[{j}]: need {{x, y}}")
            elif not (0 <= v["x"] <= 65535 and 0 <= v["y"] <= 65535):
                errors.append(f"{prefix}.vertices[{j}]: x,y must be uint16")

        # pre/post
        for key in ("pre_seconds", "post_seconds"):
            val = zone.get(key)
            if val is not None and (not isinstance(val, (int, float)) or val < 0):
                errors.append(f"{prefix}: {key} must be non-negative number")

    return errors


def parse_zones(zones_path):
    """Parse and validate zone JSON, output summary."""
    with open(zones_path) as f:
        zones = json.load(f)

    errors = validate_zones(zones)
    if errors:
        print("Validation errors:", file=sys.stderr)
        for e in errors:
            print(f"  - {e}", file=sys.stderr)
        sys.exit(1)

    class_names = {0: "person", 1: "vehicle", 2: "plate", 255: "any"}

    print(f"Validated {len(zones)} zones:\n")
    for z in zones:
        cls = class_names.get(z["trigger_class"], f"unknown({z['trigger_class']})")
        n_verts = len(z["vertices"])
        desc = z.get("description", "")
        pre = z.get("pre_seconds", 5.0)
        post = z.get("post_seconds", 3.0)
        print(f"  zone {z['zone_id']:2d}: {cls:8s} {n_verts} vertices  "
              f"pre={pre:.0f}s post={post:.0f}s  {desc}")

    print(f"\nTo apply via analysis node:")
    print(f"  analysis.apply_zone_suggestions(sensor_id, zones);")


def main():
    parser = argparse.ArgumentParser(
        description="Generate AI agent zone suggestions from camera snapshot")
    parser.add_argument("image", nargs="?", help="JPEG snapshot from sensor")
    parser.add_argument("--report", help="Detection report JSON (from generate_ai_report)")
    parser.add_argument("--example", action="store_true",
                        help="Print example zone JSON")
    parser.add_argument("--parse-zones", metavar="FILE",
                        help="Validate and summarize zone JSON file")
    args = parser.parse_args()

    if args.example:
        print_example()
    elif args.parse_zones:
        parse_zones(args.parse_zones)
    elif args.image:
        generate_prompt(args.image, args.report)
    else:
        parser.print_help()
        sys.exit(1)


if __name__ == "__main__":
    main()
