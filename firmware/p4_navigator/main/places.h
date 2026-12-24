#pragma once

#define PLACES_MAX_RESULTS 30

typedef struct {
    char   name[48];
    char   near[32];
    char   kind;          /* T town, S street, H hospital, F fuel, P police, R fire, X pharmacy, L shelter, G grocery */
    double lat, lon;
    double dist_m;
} place_t;

/* Search names containing query (case-insensitive); best matches first. -1 = no places.txt on the card */
int places_search(const char *query, place_t *out, int max, double ref_lat, double ref_lon);
const char *places_kind_name(char kind);
