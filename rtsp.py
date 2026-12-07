import gi
gi.require_version('Gst', '1.0')
gi.require_version('GstRtspServer', '1.0')
from gi.repository import Gst, GstRtspServer, GLib

Gst.init(None)

class MyFactory(GstRtspServer.RTSPMediaFactory):
    def __init__(self):
        super().__init__()
        self.set_shared(True)

    def do_create_element(self, url):
        pipeline = (
            "v4l2src device=/dev/video11 ! "
            "video/x-raw,width=640,height=480,framerate=30/1 ! "
            "mpph264enc rc-mode=cbr bps=1000000 gop=15 ! "
            "h264parse config-interval=1 ! "
            "rtph264pay name=pay0 pt=96 mtu=1400"
         )
        return Gst.parse_launch(pipeline)

server = GstRtspServer.RTSPServer()
server.set_service("8554")
factory = MyFactory()
mounts = server.get_mount_points()
mounts.add_factory("/stream", factory)
server.attach(None)

print("RTSP地址：rtsp://192.168.137.200:8554/stream")
GLib.MainLoop().run()

