// The camera's own transfers over Wi-Fi: send to a smartphone, save on a computer, show on a TV
// (docs/RE/menu/0020). The stock services do the work; everything is polled.
#pragma once

namespace uicore {

struct LinkDevice { int handle; char name[64]; bool last; };

class MediaLink {
public:
    virtual ~MediaLink() {}
    // PHONE_BROWSE: the pictures are chosen on the phone. PHONE_IMAGE and PHONE_DATE: the picture last played, or
    // every picture of its date.
    enum Kind { PHONE_BROWSE, PHONE_IMAGE, PHONE_DATE, COMPUTER, TV };
    enum State { STARTING, SEARCHING, DEVICES, CONNECTING, WAIT_PHONE, ASK_PHONE, SENDING, SHOWING, DONE, FAILED };
    enum Error { ERR_UNKNOWN, ERR_NO_AP, ERR_NO_DEVICE, ERR_AUTH, ERR_UNSUPPORTED, ERR_NO_COMPUTER, ERR_COMPUTER_AWAY,
                 ERR_DISCONNECTED, ERR_CANCELLED, ERR_NO_CARD, ERR_AIRPLANE, ERR_NO_IMAGE,
                 ERR_NOTHING_NEW };
    struct Status {
        int  state, error;
        char name[64];              // the other device, once known
        char ssid[33], key[65];     // WAIT_PHONE: what the phone has to join; the access point otherwise
    };
    virtual bool begin(int kind) = 0;
    virtual void end() = 0;                                 // may take some seconds
    virtual void status(Status *out) = 0;
    virtual int  devices(LinkDevice *out, int max) = 0;     // DEVICES
    virtual void choose(int handle) = 0;
    virtual void search() = 0;                              // DEVICES, FAILED: look again
    virtual void answer(bool yes) = 0;                      // ASK_PHONE: let the phone called `name` connect
    virtual void step(int by) = 0;                          // SHOWING: the previous or next picture
};

} // namespace uicore
