#pragma once

#include <stdio.h>

#include "momentum.h"

/* Parse "key = value" lines into cfg, starting from its current values.
 * Unknown keys and bad values are reported to err and skipped, so one typo
 * never turns the momentum off. Returns the number of problems found. */
int inertial_config_parse(FILE *in, struct inertial_config *cfg, FILE *err);

/* Defaults, then the file at path if it exists. Returns problems found, or
 * -1 when the file exists but cannot be read. */
int inertial_config_load(const char *path, struct inertial_config *cfg, FILE *err);
