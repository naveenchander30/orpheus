%global debug_package %{nil}

Name:           orpheus
Version:        %{version_}
Release:        1
Summary:        Android tablet or phone as a USB sound output
License:        Apache-2.0
URL:            https://github.com/naveenchander30/orpheus
Source0:        orpheus-%{version}.tar.gz

BuildRequires:  gcc make curl unzip
BuildRequires:  pkgconfig(libpipewire-0.3) >= 1.4
Requires:       android-tools wireplumber
Requires:       pipewire >= 1.4

%description
Plug an Android device into a Linux laptop and it becomes a sound output in
PipeWire. The audio travels over the USB cable only, and nothing gets
installed on the device.

%prep
%autosetup

%build
%make_build PREFIX=%{_prefix}

%install
%make_install PREFIX=%{_prefix} UNITS=%{_prefix}/lib/systemd/user

%files
%license LICENSE
%doc README.md
%{_bindir}/orpheus
%{_datadir}/orpheus/
%{_prefix}/lib/systemd/user/orpheus.service
