# Notice

This repository is an independent reimplementation ("clean room") of the
remote-screen viewer that ships with MPC / Force hardware.

* No source code, binary object or resource from the original application is
  included or redistributed here.
* The wire protocol, the file formats and the observable behaviour were
  recovered by static analysis of the shipped executable (strings, RTTI type
  descriptors, import tables, decompiled procedures) and by observing traffic
  between the original application and a device.
* The user interface, the text renderer and the media pipeline are original
  code written for this project; no third-party UI framework is used.
* "MPC", "Akai Professional", "Force" and related marks belong to their
  respective owners. This project is not affiliated with or endorsed by them.

Third-party components and their licences are listed in
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
