OFXR-Bridge - used by ForzaMotorsportVR for OFXR AER frame generation

Locally this folder holds the unmodified files of the "ofxr" folder of an
official OFXR-Bridge 0.4.x release (0.4.0 is build 1185), with the release's
LICENSE (GPL-3.0), THIRD_PARTY.md and licenses folder. Only these files are
needed in the game: the OpenXR layer XR_APILAYER_XRFrameBridge_diagnostic.dll,
those notices, and support\ofxr\ofxr_explicit.json (the explicit-layer
manifest the mod uses to load it). The release's other DLLs are not used by
OFXR AER in a D3D12 game. OFXR-Bridge is tig3rmast3r's work:
  https://github.com/tig3rmast3r/OFXR-Bridge

In the game folder they go in CodiesVR_OFXR, beside the mod's dxgi.dll (the
same folder name the CodiesVR GRID / DiRT mods use). The mod loads that copy
itself, for this game only: the OFXR tray need not be installed or running,
and an armed tray's copy is kept out of the game. Turn it on in the VR menu:
Frame generation > OFXR AER, then restart the game.
