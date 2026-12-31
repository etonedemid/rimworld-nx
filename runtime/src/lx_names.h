#pragma once
#include <stddef.h>
int lx_name_plain(const char *s);
void lx_name_to_card(const char *name, char *out, size_t cap);
void lx_name_from_card(const char *card, char *out, size_t cap);
