#pragma once

#include <memory>

class Detector;

bool run_rtsp_stream(const char *device, const std::shared_ptr<Detector> &detector);
