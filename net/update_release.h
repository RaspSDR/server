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
#include <vector>

typedef struct {
    std::string date, filename, sha256, link, changes;
    int maj, min;
} release_t;

// The tag a release is published under, "web-888-20270101". The release date --
// and so both version numbers the admin panel compares -- comes out of it, which
// is why asking for one release by date is one URL.
#define RELEASE_TAG_PREFIX "web-888-"

// One file a release offers for download, as GitHub's release API describes it.
// sha256 is empty when the API gave no usable digest for the asset, which is what
// keeps an unverifiable download from being offered at all.
typedef struct {
    std::string name, url, sha256;
} release_asset_t;

// One release as the GitHub releases API describes it. unusable is empty when the
// object can be offered and otherwise says why it cannot: a draft, or a
// prerelease/draft marker that is not the true/false the API is meant to send. It
// is kept rather than dropped so the reason an update passed a release over
// reaches the log instead of being a silent skip.
typedef struct {
    std::string date, tag, body, unusable;
    bool prerelease;
    std::vector<release_asset_t> assets;
} github_release_t;

// Parse the body of a GitHub releases API call: one release object
// (/releases/latest, /releases/tags/<tag>) or an array of them (/releases). False
// only when the body is not that JSON at all, or has more structure than the
// parser was given room for. A release that carries nothing installable parses,
// and is passed over by release_select() with the reason.
bool github_releases_parse(const char* json, std::vector<github_release_t>* releases);

// The release an update should offer out of the parsed ones: the newest by
// version, drafts and prereleases filtered by allow_prerelease, and the receiver
// apk to download. A card image can be published for reflashing, but it is not an
// OTA installer. loopback_base is the only http base an update may fetch from
// (empty in production, where a link has to be https). reason says what was passed
// over when false.
bool release_select(const std::vector<github_release_t>& releases, bool allow_prerelease,
    const std::string& loopback_base, release_t* release, std::string* reason);

// The release list in the shape the admin release picker already reads:
// {"releases":{"20270101":{"date":...,"changes":[...],"downloads":[...]}}}. The
// GitHub API's own shape has neither the version key the picker sorts on nor a
// place for the files this receiver has already cached, so the conversion happens
// here rather than in the browser: the picker keeps working unchanged while the
// query behind it changes. Prereleases are left out unless the channel allows
// them. running_maj/running_min optionally omit the version already running;
// -1 disables that filter.
std::string release_list_json(const std::vector<github_release_t>& releases, bool allow_prerelease,
    const std::string& loopback_base, int running_maj = -1, int running_min = -1);

// The release notes as the list of one-line changes the update panel shows. GitHub
// release notes are markdown, so the bullet lines are what a change is; a release
// with no bullets gets its text as one entry rather than nothing.
std::vector<std::string> release_changes(const std::string& body);

// The version an apk file name carries, "2027.101" out of
// "web888-server-2027.101-r0.apk". Empty if the name has no version segment.
std::string apk_filename_version(const std::string& filename);

// One step of installing a release package. needs_target marks the steps that
// run a program only the receiver has (apk, lbu); the native harness runs on a
// machine that is not the receiver and skips those, while the file steps it can
// run for real are the ones an update leaves behind on the card.
typedef struct {
    std::string command;
    bool needs_target;
} apk_step_t;

bool is_https_url(const std::string& url);
bool url_matches_base(const std::string& url, const std::string& base);

// A package link has to be https, unless the caller supplies a loopback base
// that it is willing to fetch http from. net/update.cpp supplies that base only
// in a native harness build, so the exception cannot be reached in production.
bool is_valid_release_url(const std::string& url, const std::string& loopback_base);

// "2026-10-14" -> maj 2026, min 1014; also the version number pair
bool release_date_to_version(const std::string& date, int* maj, int* min);

bool is_hex_sha256(const std::string& sha256);

// a name that is safe to join onto the update directory for the apk installer
bool is_safe_release_filename(const std::string& filename);

// an apk package for the receiver rather than a card image: put in the package
// repository the boot installs from, never unpacked
bool is_apk_release_filename(const std::string& filename);

// The package name part of an apk file name, "web888-server" out of
// "web888-server-2027.101-r0.apk". Empty if the name is not a package name.
// It is what an update uses to find the older files of the same package, and
// what the install service on the card looks for.
std::string apk_package_name(const std::string& filename);

// The one installer the running receiver uses. A full card image is a release
// asset for reflashing, not something this update path unpacks.
bool is_installable_release_filename(const std::string& filename);

// What an apk release does to the card, in the order it has to do it. Nothing is
// installed into the running system and nothing is unpacked around it: the
// package is put where the next boot can find it, and a reboot applies it,
// because the RAM disk that holds every program on this receiver is rebuilt at
// every boot.
//
// The boot does not install it out of /etc/apk/world. The package is unsigned,
// and the initramfs runs 'apk add $(cat /etc/apk/world)' without
// --allow-untrusted: measured on a receiver, an unsigned package there exits 99
// with "UNTRUSTED signature", and because apk resolves the whole world list
// before installing anything, that failure takes the normal packages with it.
// So the update leaves a package file plus the service that installs it, and
// that service passes --allow-untrusted for it. The service is written from the
// copy compiled into the running server, which is why an image that predates the
// package can be updated to one that has it.
// archive is the downloaded package, package_dir the directory on the card the
// next boot installs from, and root_dir the directory the package's paths are
// relative to -- "/" on the receiver, and the update root a native harness is
// confined to. package_name and filename come from the release manifest.
typedef struct {
    std::string archive, package_dir, root_dir, package_name, filename;
} apk_install_t;

// One of the /etc/init.d services the receiver's boot reads: the install service
// for the package, and the two that run the programs the package installs. They
// are named here rather than in the package because a service that arrives from a
// package during a boot is a service openrc does not know about: it caches the
// dependency tree before the boot runlevel installs anything, and a service
// missing from that cache is never started, silently. CMakeLists.txt embeds the
// text of each from packaging/apkovl/ , the same files the image build puts in the
// apkovl, and the comment there records both measurements.
typedef struct {
    const char* path;      // where it lives, relative to /etc
    const char* name;      // the service name rc-update is given
    const char* runlevel;  // the runlevel that has to hold the link
    const char* text;      // the copy compiled into this binary
} apkovl_service_t;

// In the order an update writes them. Terminated by a NULL text so adding a
// service is one line in CMakeLists.txt and one here.
extern const apkovl_service_t kiwi_apkovl_services[];

// The service as a path under root_dir, spelled the way the image build and the
// service itself spell it.
std::string apkovl_service_file(const std::string& root_dir, const char* path);

// True if the copy under root_dir is missing or differs from the text this binary
// was built with.
bool apkovl_service_out_of_date(const std::string& root_dir, const apkovl_service_t& service);

// Where an update writes a service before renaming it into place, and the symlink
// rc-update writes for it.
std::string apkovl_service_staged_file(const std::string& root_dir, const char* path);
std::string apkovl_service_runlevel_link(const std::string& root_dir, const apkovl_service_t& service);

// True if any service is out of date or any runlevel link is missing. An update
// uses this to decide whether it has to touch /etc at all -- and it does touch
// it, and saves it to the card, before the new package is put where the boot will
// find it.
bool apkovl_services_need_change(const std::string& root_dir);

// The steps that make the next boot run all of them: each staged copy put in
// place and given its mode bits, each runlevel link, and then one save of /etc to
// the card, which is where the next boot reads both from.
std::vector<apk_step_t> apkovl_service_enable_steps(const std::string& root_dir);

// The steps that put the package where the boot service will find it, and take
// back the space the version it replaces was using.
std::vector<apk_step_t> package_publish_steps(const apk_install_t& install);
