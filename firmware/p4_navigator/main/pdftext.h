#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Extract readable text from a PDF held in memory. Returns false if none found. */
bool pdf_extract_text(const uint8_t *pdf, size_t len, char *out, size_t cap, int *pages);
