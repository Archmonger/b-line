// B-Line · an image's embedding could not be produced while its prompt rows were being processed.
// Thrown by a model before the prefill call touches the device; the engine ends that one request, never the server.
// Copyright 2026 nxtlvltech. Apache-2.0 (see LICENSE, NOTICE).
#pragma once

#include <stdexcept>
#include <string>

namespace xenithium::util {

class MediaRowsError : public std::runtime_error {
 public:
  explicit MediaRowsError(const std::string &what) : std::runtime_error(what) {}
};

}  // namespace xenithium::util
