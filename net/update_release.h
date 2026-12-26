/*
Copyright (c) 2016 John Seamons, ZL4VO/KF6VO

Release manifest parsing and validation, split out of net/update.cpp so the
rules a downloaded manifest has to satisfy can be unit tested without the
receiver runtime. Everything here is pure: no kiwi allocation, no coroutines,
no filesystem and no network.

net/update.cpp decides *when* an http link is acceptable by supplying a
loopback base; the rules below are pure and take that decision as an argument.
*/

#pragma once

#include <string>

typedef struct {
    std::string date, filename, sha256, link, mirror, changes;
    int maj, min;
} release_t;

bool is_https_url(const std::string& url);
bool url_matches_base(const std::string& url, const std::string& base);

// A package link has to be https, unless the caller supplies a loopback base
// that it is willing to fetch http from. net/update.cpp supplies that base only
// in a native harness build, so the exception cannot be reached in production.
bool is_valid_release_url(const std::string& url, const std::string& loopback_base);

// "2026-10-14" -> maj 2026, min 1014; also the version number pair
bool release_date_to_version(const std::string& date, int* maj, int* min);

bool is_hex_sha256(const std::string& sha256);

// a name that is safe to join onto the update directory and pass to unzip
bool is_safe_release_filename(const std::string& filename);

// a full SD-card image rather than an overlay of the running installation
bool is_sd_image_release_filename(const std::string& filename);

// one path as listed by "unzip -Z1", checked before anything is unpacked
bool archive_entry_path_safe(const char* path);

bool release_parse(const char* json, release_t* release, const std::string& loopback_base);
