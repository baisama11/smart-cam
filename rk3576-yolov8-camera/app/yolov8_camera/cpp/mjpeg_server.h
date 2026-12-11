#pragma once

class Detector;
class EventRecorder;

bool run_mjpeg_server(const char *device, Detector &detector,
                      const char *recordings_directory = nullptr);
