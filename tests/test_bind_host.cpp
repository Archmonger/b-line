// Host-only gate for the bind guard (issue #9): the engine bound 0.0.0.0 and started with no API key unless
// --api-key-file was given, so running start-server.sh directly left an open inference endpoint on every network.
// The gate drives the server's own command line (server_cli::parse, tools/server/options.cpp built into this gate)
// and checks:
//   the default bind is loopback (127.0.0.1) now;
//   a non-loopback bind (0.0.0.0, a LAN address) with no API key is refused with exit code 2 and an error naming
//     the host, --api-key-file and --allow-insecure-bind / XEN_ALLOW_INSECURE_BIND;
//   the same bind is accepted with --api-key-file, with --allow-insecure-bind, and with XEN_ALLOW_INSECURE_BIND=1;
//     XEN_ALLOW_INSECURE_BIND=0 and the empty value leave it off, as every XEN_ switch;
//   loopback hosts (127.0.0.0/8, ::1, localhost) need no key; --plan opens no socket and is never refused;
//   an empty or malformed --host is refused;
//   the one real socket the gate opens binds 127.0.0.1 on a spare high test port (18791): the parsed default host
//     binds and serves a connection there, and the refused parse left nothing listening on that port. The gate
//     never binds a non-loopback address (a refusal happens in parse(), before the server opens any socket:
//     main() returns its code before it builds the server).
// No GPU, no checkpoint, no network beyond one loopback socket; the API key file holds a dummy value that is
// never printed.
// Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <vector>

#include "../tools/server/options.hpp"  // the server's own command line (built into this gate)
#include "xenithium/serve/options.hpp"

namespace {

int g_failures = 0;
void expect(bool ok, const std::string &what) {
  std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

// The spare high test port the one real socket binds (GOOD.md: tests use spare ports; nothing else here takes it).
constexpr int kPort = 18791;

int parse_line(const std::vector<const char *> &args, xenithium::serve::Options &o) {
  std::vector<char *> argv;
  for (const char *a : args) argv.push_back(const_cast<char *>(a));
  return xenithium::server_cli::parse(static_cast<int>(argv.size()), argv.data(), o);
}

// parse_line with stderr captured to a file and returned (the refusal's message is part of the behaviour).
int parse_capturing(const std::vector<const char *> &args, xenithium::serve::Options &o, std::string &err) {
  char path[] = "/tmp/xenithium-bind-host-XXXXXX";
  const int fd = ::mkstemp(path);
  if (fd < 0) {
    err = std::string("mkstemp: ") + std::strerror(errno);
    return -99;
  }
  ::close(fd);
  std::fflush(stderr);
  const int saved = ::dup(STDERR_FILENO);
  const int cap = ::open(path, O_WRONLY | O_TRUNC, 0600);
  if (cap < 0 || ::dup2(cap, STDERR_FILENO) < 0) {
    if (cap >= 0) ::close(cap);
    if (saved >= 0) ::dup2(saved, STDERR_FILENO);
    ::unlink(path);
    err = std::string("stderr capture: ") + std::strerror(errno);
    return -99;
  }
  ::close(cap);
  const int rc = parse_line(args, o);
  std::fflush(stderr);
  if (saved >= 0) ::dup2(saved, STDERR_FILENO);
  ::close(saved);
  FILE *f = ::fopen(path, "r");
  if (f) {
    char buf[4096];
    while (std::fgets(buf, sizeof buf, f)) err += buf;
    ::fclose(f);
  }
  ::unlink(path);
  return rc;
}

bool has(const std::string &hay, const std::string &needle) { return hay.find(needle) != std::string::npos; }

// ---- the command line ---------------------------------------------------------------------------------------------------

void test_cli() {
  ::unsetenv("XEN_ALLOW_INSECURE_BIND");  // the gate owns this variable for these checks

  xenithium::serve::Options d;
  expect(parse_line({"xenithium-server", "--model", "/tmp"}, d) == -1 && d.host == "127.0.0.1",
         "options: the default bind is loopback 127.0.0.1 (issue #9)");

  xenithium::serve::Options r;
  std::string err;
  const int rc = parse_capturing({"xenithium-server", "--model", "/tmp", "--host", "0.0.0.0"}, r, err);
  expect(rc == 2, "options: a non-loopback bind with no API key is refused with exit code 2");
  expect(has(err, "refusing to bind 0.0.0.0") && has(err, "--api-key-file") && has(err, "--allow-insecure-bind") &&
             has(err, "XEN_ALLOW_INSECURE_BIND"),
         "options: the refusal names the host, --api-key-file and --allow-insecure-bind / XEN_ALLOW_INSECURE_BIND");

  xenithium::serve::Options lan;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--host", "192.168.7.9"}, lan) == 2,
         "options: a LAN address with no API key is refused too");

  // A real key file (a dummy value, never printed): the guard only checks that one is named; the server reads it.
  char key_path[] = "/tmp/xenithium-bind-host-key-XXXXXX";
  const int kfd = ::mkstemp(key_path);
  bool key_ok = kfd >= 0;
  if (key_ok) {
    const std::string dummy = "dummy-not-a-real-key\n";
    if (::write(kfd, dummy.data(), dummy.size()) < 0) key_ok = false;
    ::close(kfd);
  }
  xenithium::serve::Options keyed;
  expect(key_ok && parse_line({"xenithium-server", "--model", "/tmp", "--host", "0.0.0.0", "--api-key-file", key_path},
                              keyed) == -1 &&
             keyed.host == "0.0.0.0",
         "options: a non-loopback bind with an API key file is accepted");

  xenithium::serve::Options flag;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--host", "0.0.0.0", "--allow-insecure-bind"}, flag) == -1 &&
             flag.host == "0.0.0.0",
         "options: --allow-insecure-bind accepts the non-loopback bind");

  ::setenv("XEN_ALLOW_INSECURE_BIND", "1", 1);
  xenithium::serve::Options ev;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--host", "0.0.0.0"}, ev) == -1,
         "options: XEN_ALLOW_INSECURE_BIND=1 accepts the non-loopback bind");
  ::setenv("XEN_ALLOW_INSECURE_BIND", "0", 1);
  xenithium::serve::Options zero;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--host", "0.0.0.0"}, zero) == 2,
         "options: XEN_ALLOW_INSECURE_BIND=0 keeps the refusal (as every XEN_ switch)");
  ::setenv("XEN_ALLOW_INSECURE_BIND", "", 1);
  xenithium::serve::Options empty_env;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--host", "0.0.0.0"}, empty_env) == 2,
         "options: an empty XEN_ALLOW_INSECURE_BIND keeps the refusal");
  ::unsetenv("XEN_ALLOW_INSECURE_BIND");

  for (const char *h : {"127.0.0.1", "127.23.5.9", "localhost", "::1"}) {
    xenithium::serve::Options lb;
    expect(parse_line({"xenithium-server", "--model", "/tmp", "--host", h}, lb) == -1,
           std::string("options: loopback host ") + h + " needs no key");
  }

  xenithium::serve::Options plan;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--host", "0.0.0.0", "--plan"}, plan) == -1 && plan.plan,
         "options: --plan opens no socket and is never refused for the host");

  xenithium::serve::Options eh;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--host", ""}, eh) == 2,
         "options: an empty --host is refused");
  for (const char *h : {"1.2.3", "127.0.0.256", "1.2.3.4.5"}) {
    xenithium::serve::Options mh;
    expect(parse_line({"xenithium-server", "--model", "/tmp", "--host", h}, mh) == 2,
           std::string("options: the malformed --host ") + h + " is refused");
  }

  if (key_ok) ::unlink(key_path);
}

// ---- the one real socket: loopback only, on the spare high test port -----------------------------------------------------

void test_loopback_bind() {
  const std::string port_arg = std::to_string(kPort);
  // The refused parse (0.0.0.0, no key) left nothing listening: the port below is still free for the loopback bind.
  xenithium::serve::Options refused;
  ::unsetenv("XEN_ALLOW_INSECURE_BIND");
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--host", "0.0.0.0", "--port", port_arg.c_str()}, refused) == 2,
         "bind: the refused parse exits before any socket (exit 2 again)");

  // The parsed default host binds, on loopback only.
  xenithium::serve::Options d;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--port", port_arg.c_str()}, d) == -1,
         "bind: the default launch validates");
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  bool bound = fd >= 0;
  std::string err;
  sockaddr_in a{};
  if (bound) {
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<uint16_t>(kPort));
    if (::inet_pton(AF_INET, d.host.c_str(), &a.sin_addr) != 1) {
      err = "inet_pton of the parsed host " + d.host;
      bound = false;
    }
  }
  if (bound && ::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) {
    err = std::string("bind 127.0.0.1:") + port_arg + ": " + std::strerror(errno);
    bound = false;
  }
  if (bound && ::listen(fd, 4) != 0) {
    err = std::string("listen: ") + std::strerror(errno);
    bound = false;
  }
  expect(bound, "bind: the default host " + d.host + " binds 127.0.0.1 on the spare test port " + port_arg +
                    (err.empty() ? "" : " (" + err + ")"));

  if (bound) {
    // The bound socket is the loopback one on the test port, and it serves a connection.
    char addr[INET_ADDRSTRLEN] = {};
    sockaddr_in named{};
    socklen_t nl = sizeof named;
    const bool named_ok = ::getsockname(fd, reinterpret_cast<sockaddr *>(&named), &nl) == 0 && nl == sizeof named &&
                          named.sin_family == AF_INET && named.sin_port == htons(static_cast<uint16_t>(kPort)) &&
                          ::inet_ntop(AF_INET, &named.sin_addr, addr, sizeof addr) != nullptr;
    expect(named_ok && std::strcmp(addr, "127.0.0.1") == 0,
           std::string("bind: the listening socket is on ") + addr + ":" + port_arg);

    const int c = ::socket(AF_INET, SOCK_STREAM, 0);
    bool served = c >= 0;
    if (served) {
      sockaddr_in ca{};
      ca.sin_family = AF_INET;
      ca.sin_port = htons(static_cast<uint16_t>(kPort));
      ::inet_pton(AF_INET, "127.0.0.1", &ca.sin_addr);
      if (::connect(c, reinterpret_cast<sockaddr *>(&ca), sizeof ca) != 0) served = false;
    }
    int accepted = -1;
    if (served) {
      accepted = ::accept(fd, nullptr, nullptr);
      if (accepted < 0) served = false;
    }
    expect(served, "bind: a client reaches 127.0.0.1:" + port_arg + " and the socket accepts it");
    if (accepted >= 0) ::close(accepted);
    if (c >= 0) ::close(c);
    ::close(fd);
  } else if (fd >= 0) {
    ::close(fd);
  }
}

}  // namespace

int main() {
  std::printf("== bind-host gate (issue #9) ==\n");
  try {
    test_cli();
    test_loopback_bind();
  } catch (const std::exception &e) {
    std::printf("[FAIL] exception: %s\n", e.what());
    ++g_failures;
  }
  if (g_failures) {
    std::printf("bind-host gate: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("bind-host gate: all checks passed\n");
  return 0;
}