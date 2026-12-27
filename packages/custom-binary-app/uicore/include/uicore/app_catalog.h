// Android applications stored in the camera (menu S59, S67; docs/RE/menu/0020).
#pragma once

namespace uicore {

struct AppEntry { char package[72]; char name[64]; bool builtIn; };

class AppCatalog {
public:
    virtual ~AppCatalog() {}
    virtual int  list(AppEntry *out, int max) = 0;          // -1 = the storage cannot be read
    virtual bool canLaunch() = 0;                           // Android is running
    virtual bool launch(const char *package) = 0;
    // The application a phone's touch on the N mark starts.
    virtual bool oneTouch(char *package, int n) = 0;
    virtual bool setOneTouch(const char *package) = 0;      // true = stored
};

} // namespace uicore
