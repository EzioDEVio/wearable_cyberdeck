#!/usr/bin/env python3
"""Fetch a small OpenStreetMap extract (roads, water, parks, place names) for a bounding box
via the Overpass API and save it as JSON for osm_render.py.
Data (c) OpenStreetMap contributors, ODbL - offline use is allowed with attribution.

    python osm_fetch.py --bbox 38.85 -77.10 38.95 -76.98 --out my_area.json
"""
import argparse
import json
import time
import sys
import urllib.parse
import urllib.request

UA = "cyberdeck-map-prep/1.0"
URLS = ["https://overpass-api.de/api/interpreter", "https://overpass.private.coffee/api/interpreter",
        "https://overpass.kumi.systems/api/interpreter"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bbox", type=float, nargs=4, metavar=("S", "W", "N", "E"), required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--major", action="store_true", help="overview: main roads, big water, towns only")
    ap.add_argument("--pois", action="store_true", help="services: hospitals, fuel, police, fire, pharmacy, shelters, groceries, towns")
    a = ap.parse_args()
    s, w, n, e = a.bbox
    bb = f"{s},{w},{n},{e}"
    if a.pois:
        q = f"""
[out:json][timeout:300];
(
  nwr["amenity"~"^(hospital|fuel|police|fire_station|pharmacy|shelter)$"]({bb});
  nwr["emergency"="assembly_point"]({bb});
  nwr["shop"="supermarket"]({bb});
  node["place"~"^(city|town|village|suburb|neighbourhood|hamlet)$"]({bb});
);
out center tags;
"""
    elif a.major:
        q = f"""
[out:json][timeout:300];
(
  way["highway"~"^(motorway|trunk|primary|secondary|motorway_link|trunk_link)$"]({bb});
  way["natural"="water"]["water"!~"^(pond|reservoir|basin|wastewater)$"]({bb});
  relation["natural"="water"]({bb});
  way["natural"="coastline"]({bb});
  way["natural"="bay"]({bb});
  relation["natural"="bay"]({bb});
  way["leisure"="nature_reserve"]({bb});
  way["aeroway"~"^(runway|aerodrome)$"]({bb});
  node["place"~"^(city|town|suburb)$"]({bb});
);
out geom;
"""
    else:
        q = f"""
[out:json][timeout:180];
(
  way["highway"~"^(motorway|trunk|primary|secondary|tertiary|unclassified|residential|motorway_link|trunk_link|primary_link|secondary_link|tertiary_link|living_street|service)$"]({bb});
  way["natural"="water"]({bb});
  relation["natural"="water"]({bb});
  way["natural"="coastline"]({bb});
  way["natural"="bay"]({bb});
  relation["natural"="bay"]({bb});
  way["waterway"~"^(river|canal|stream)$"]({bb});
  way["leisure"~"^(park|golf_course|nature_reserve)$"]({bb});
  way["aeroway"~"^(runway|aerodrome)$"]({bb});
  way["railway"="rail"]({bb});
  node["place"~"^(suburb|neighbourhood|quarter|village|town|city|hamlet)$"]({bb});
);
out geom;
"""
    data = urllib.parse.urlencode({"data": q}).encode()
    js = None
    for attempt in range(6):
        url = URLS[attempt % len(URLS)]
        try:
            req = urllib.request.Request(url, data=data, headers={"User-Agent": UA})
            with urllib.request.urlopen(req, timeout=300) as r:
                js = json.load(r)
            break
        except Exception as ex:
            print(f"  {url}: {ex}, retrying")
            time.sleep(10)
    if js is None:
        return 1
    js["bbox"] = [s, w, n, e]
    json.dump(js, open(a.out, "w"))
    print(f"{len(js.get('elements', []))} elements -> {a.out}")


if __name__ == "__main__":
    sys.exit(main())
