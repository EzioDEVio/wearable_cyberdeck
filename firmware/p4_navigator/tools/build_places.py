#!/usr/bin/env python3
"""Build maps/places.txt (offline search index for the deck) from OSM extracts.
Line format: name \\t lat \\t lon \\t kind \\t near
kinds: T town/place, S street, H hospital, F fuel, P police, R fire station, X pharmacy, L shelter, G grocery

    python build_places.py --out places.txt --pois pois.json --streets a.json b.json ...
"""
import argparse, json, math

KIND = {"hospital": "H", "fuel": "F", "police": "P", "fire_station": "R", "pharmacy": "X", "shelter": "L"}
TOWN_RANK = {"city": 0, "town": 1, "village": 2, "suburb": 3, "neighbourhood": 4, "hamlet": 4}


def dist(a, b):
    dl = (a[1] - b[1]) * math.cos(math.radians(a[0])) * 111.32
    return math.hypot((a[0] - b[0]) * 110.57, dl)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--pois", required=True)
    ap.add_argument("--streets", nargs="+", required=True)
    a = ap.parse_args()
    rows = []
    towns = []
    for e in json.load(open(a.pois))["elements"]:
        tg = e.get("tags", {})
        name = tg.get("name")
        if e["type"] == "node":
            pos = (e["lat"], e["lon"])
        elif "center" in e:
            pos = (e["center"]["lat"], e["center"]["lon"])
        else:
            continue
        if "place" in tg:
            if name:
                towns.append((pos, name, TOWN_RANK.get(tg["place"], 5)))
            continue
        k = KIND.get(tg.get("amenity"))
        if tg.get("shop") == "supermarket":
            k = "G"
        if tg.get("emergency") == "assembly_point":
            k = "L"
        if not k:
            continue
        if not name:
            name = tg.get("brand") or {"H": "Hospital", "F": "Fuel", "P": "Police", "R": "Fire Station",
                                       "X": "Pharmacy", "L": "Shelter", "G": "Grocery"}[k]
        rows.append([name, pos, k])
    for pos, name, r in towns:
        rows.append([name, pos, "T"])
    # streets: one entry per name per 3 km cluster
    segs = {}
    seen = set()
    for f in a.streets:
        for e in json.load(open(f))["elements"]:
            if e["type"] != "way" or "highway" not in e.get("tags", {}) or e["id"] in seen:
                continue
            seen.add(e["id"])
            name = e["tags"].get("name")
            if not name or "geometry" not in e:
                continue
            g = e["geometry"][len(e["geometry"]) // 2]
            segs.setdefault(name, []).append((g["lat"], g["lon"]))
            ref = e["tags"].get("ref")
            if ref and e["tags"]["highway"] in ("motorway", "trunk", "primary"):
                for r in ref.split(";"):
                    segs.setdefault(r.strip(), []).append((g["lat"], g["lon"]))
    for name, pts in segs.items():
        clusters = []
        for p in pts:
            for c in clusters:
                if dist(c[0], p) < 3.0:
                    c[1].append(p)
                    break
            else:
                clusters.append([p, [p]])
        for c0, members in clusters:
            cy = sum(m[0] for m in members) / len(members)
            cx = sum(m[1] for m in members) / len(members)
            best = min(members, key=lambda m: dist(m, (cy, cx)))
            rows.append([name, best, "S"])
    # nearest town for context
    out = []
    for name, pos, k in rows:
        near = ""
        bd = 15.0
        for tp, tn, tr in towns:
            if tr > 3 or tn == name:
                continue
            d = dist(tp, pos)
            if d < bd:
                bd, near = d, tn
        name = name.replace("\t", " ")[:47]
        out.append(f"{name}\t{pos[0]:.6f}\t{pos[1]:.6f}\t{k}\t{near[:31]}")
    out.sort(key=str.lower)
    open(a.out, "w", encoding="utf-8", newline="\n").write("\n".join(out) + "\n")
    print(len(out), "entries ->", a.out)


if __name__ == "__main__":
    main()
