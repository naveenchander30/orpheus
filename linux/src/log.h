#ifndef ORPHEUS_LOG_H
#define ORPHEUS_LOG_H

#include <stdbool.h>
#include <stdio.h>

extern bool log_verbose;

#define log_info(fmt, ...)	fprintf(stderr, fmt "\n", ##__VA_ARGS__)
#define log_error(fmt, ...)	fprintf(stderr, "error: " fmt "\n", ##__VA_ARGS__)
#define log_debug(fmt, ...)	do { if (log_verbose) log_info(fmt, ##__VA_ARGS__); } while (0)

#endif
