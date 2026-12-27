// Wireless settings of the camera as its own menu offers them: registered access points, WPS, device name
// (docs/RE/menu/0020). Unlike uicore::Wifi there is no lasting connection here: the camera connects once to
// check an access point, registers it and disconnects. Every call returns at once; progress is polled.
#pragma once

namespace uicore {

enum ApSecurity { APS_OPEN = 0, APS_WEP, APS_WPA, APS_UNSUPPORTED };
struct AccessPoint {
    int  handle;                    // 0 = typed in by hand, not known to the camera yet
    char ssid[33];
    int  signal;                    // 0..100
    int  security;                  // ApSecurity
    bool saved, priority, autoIp;
    char key[65];                   // the stored or typed password
    char ip[16], mask[16], gateway[16];
    AccessPoint() : handle(0), signal(0), security(APS_OPEN), saved(false), priority(false), autoIp(true) {
        ssid[0] = key[0] = ip[0] = mask[0] = gateway[0] = 0;
    }
};

class Wireless {
public:
    virtual ~Wireless() {}
    // The radio service. begin() starts it, state() follows it, end() stops it and may take some seconds.
    enum State { STARTING, READY, FAILED };
    virtual bool begin() = 0;
    virtual void end() = 0;
    virtual int  state() = 0;

    virtual void scan() = 0;
    // -1 = no result yet.
    virtual int  found(AccessPoint *out, int max) = 0;
    virtual int  saved(AccessPoint *out, int max) = 0;
    virtual bool savedFull() = 0;

    enum Result { RUNNING = -1, OK = 0, WRONG_KEY, WRONG_KEY_OR_IP, NOT_FOUND, WRONG_IP, TIMEOUT, CANCELLED, ERROR };
    // Connect with these settings and register the access point when it worked.
    virtual bool registerAp(const AccessPoint &ap) = 0;
    virtual bool removeAp(int handle) = 0;
    virtual bool startWps(bool pin) = 0;
    // Outcome of the last of the three. text = the PIN to type while WPS runs, the network name when done.
    virtual int  result(char *text, int n) = 0;
    virtual void cancel() = 0;

    // Need no radio.
    virtual bool deviceName(char *out, int n) = 0;
    virtual bool setDeviceName(const char *name) = 0;      // true = read back
};

} // namespace uicore
