# Built by ./scripts/package.sh rpm in a clean Fedora container. The shared
# library dependencies (libavcodec and friends, libpipewire, alsa-lib, GLib,
# GTK, libappindicator) are generated from the binaries, so `dnf install` of
# the resulting RPM pulls them in. DD+ and TrueHD require a libavcodec
# build with those encoders. ac3spdif-probe lists the available encoders.

%global appid org.ac3spdif.App

Name:           ac3spdif
Version:        0.2.0
Release:        1%{?dist}
Summary:        Dolby Digital Live and DTS Connect for Linux
License:        MIT
URL:            https://github.com/mihir-io/ac3spdif-linux
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc-c++
BuildRequires:  cmake >= 3.20
BuildRequires:  ninja-build
BuildRequires:  pkgconfig(libpipewire-0.3)
BuildRequires:  pkgconfig(alsa)
BuildRequires:  pkgconfig(libavcodec)
BuildRequires:  pkgconfig(libavformat)
BuildRequires:  pkgconfig(libavutil)
BuildRequires:  pkgconfig(libswresample)
BuildRequires:  pkgconfig(gio-2.0)
BuildRequires:  pkgconfig(glib-2.0)
BuildRequires:  pkgconfig(gtk+-3.0)
BuildRequires:  pkgconfig(appindicator3-0.1)
BuildRequires:  desktop-file-utils
BuildRequires:  appstream

# The sound server the virtual sink and the passthrough transport live in.
# The direct ALSA transport works without it.
Recommends:     pipewire
Recommends:     wireplumber
# GNOME shows the tray icon only with this extension; every other desktop
# shows it natively.
Suggests:       gnome-shell-extension-appindicator

%description
Captures system audio and encodes it in real time for a surround receiver.
AC-3 and DTS Core work over S/PDIF or HDMI. HDMI also carries Dolby Digital
Plus, Dolby TrueHD and experimental DTS-HD Master Audio up to 7.1.

A virtual PipeWire sink becomes the system output; whatever plays into it is
encoded in-process with ffmpeg's libraries and sent as a native passthrough
stream to the digital output, or straight to the ALSA device for the lowest
latency. Includes the ac3spdif-app tray application, the ac3spdif command line,
which can run as a systemd user service from login, and ac3spdif-probe.

%prep
%autosetup -n %{name}-%{version}

%build
%cmake -GNinja -DBUILD_APP=ON -DBUILD_TESTS=ON
%cmake_build

%install
%cmake_install

%check
%ctest
desktop-file-validate %{buildroot}%{_datadir}/applications/%{appid}.desktop
appstreamcli validate --no-net %{buildroot}%{_metainfodir}/%{appid}.metainfo.xml

%files
%license LICENSE
%doc README.md
%{_bindir}/ac3spdif
%{_bindir}/ac3spdif-app
%{_bindir}/ac3spdif-probe
%{_datadir}/ac3spdif/
%{_datadir}/applications/%{appid}.desktop
%{_datadir}/icons/hicolor/scalable/apps/%{appid}.svg
%{_metainfodir}/%{appid}.metainfo.xml

%changelog
* Sun Dec 20 2026 ac3spdif contributors - 0.2.0-1
- Add an optional native PipeWire encoder sink and a per-launch preference
- Support all five codecs with either native input or monitor capture

* Sun Dec 20 2026 ac3spdif contributors - 0.1.0-4
- Add DTS-HD MA compatibility mode for direct HDMI with 24-bit stereo or 16-bit 5.1

* Sun Dec 20 2026 ac3spdif contributors - 0.1.0-3
- Add Dolby Digital Plus, TrueHD and DTS-HD Master Audio over HDMI
- Keep Plasma Bigscreen controls available in the status window

* Wed Dec 02 2026 Mihir Joshi <mihir3535@gmail.com> - 0.1.0-2
- Build package for Fedora 45

* Sat Sep 26 2026 Mihir Joshi <mihir3535@gmail.com> - 0.1.0-1
- First release
