#!/usr/bin/env python3
"""Build sea polygons (open sea, bays...) from OSM coastline ways for osm_render.py.
OSM coastlines are drawn with land on the left, so every face cut out of the bbox by the
coastline is classified by which side of its nearest coastline it lies on.

    python osm_sea.py in1.json [in2.json ...] --bbox S W N E --out sea.json
"""
import argparse
import json
import sys

from shapely.geometry import LineString, Point, box, mapping
from shapely.ops import linemerge, polygonize, unary_union


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("data", nargs="+")
    ap.add_argument("--bbox", type=float, nargs=4, required=True, metavar=("S", "W", "N", "E"))
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    s, w, n, e = a.bbox
    seen, lines = set(), []
    for f in a.data:
        for el in json.load(open(f))["elements"]:
            if el["type"] == "way" and el.get("tags", {}).get("natural") == "coastline" and el["id"] not in seen:
                seen.add(el["id"])
                lines.append(LineString([(g["lon"], g["lat"]) for g in el["geometry"]]))
    frame = box(w, s, e, n)
    merged = linemerge(lines)
    coast = list(merged.geoms) if hasattr(merged, "geoms") else [merged]
    noded = unary_union([frame.exterior] + [c.intersection(frame) for c in coast])
    faces = list(polygonize(noded))
    sea, land = [], []
    for fc in faces:
        p = fc.representative_point()
        best, bd = None, 1e9
        for c in coast:
            d = c.distance(p)
            if d < bd:
                best, bd = c, d
        t = best.project(p)
        a0 = best.interpolate(max(t - 1e-5, 0))
        a1 = best.interpolate(min(t + 1e-5, best.length))
        cross = (a1.x - a0.x) * (p.y - a0.y) - (a1.y - a0.y) * (p.x - a0.x)
        (land if cross > 0 else sea).append(fc)
    out = {"bbox": [s, w, n, e], "sea": [], "elements": []}
    for fc in sea:
        out["sea"].append({"ext": [[x, y] for x, y in fc.exterior.coords],
                           "holes": [[[x, y] for x, y in r.coords] for r in fc.interiors]})
    json.dump(out, open(a.out, "w"))
    print(f"{len(coast)} coastline chains, {len(faces)} faces, {len(sea)} sea, {len(land)} land -> {a.out}")


if __name__ == "__main__":
    sys.exit(main())
