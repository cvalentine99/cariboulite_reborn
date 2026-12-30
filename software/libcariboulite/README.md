# CaribouLite RPI API
This folder contains the low-level and SoapySDR APIs for CaribouLite

# Building
The `install.sh` in the main folder of the repository does all of this, and checks the system settings. To build only the library, follow these steps.

Get the code with `git clone`, a downloaded zip file does not work. Then fetch the submodule, in the main folder of the repository:
```
git submodule update --init
```

Dependencies installation:
```
# Update the package definitions
sudo apt update

# compiler, cmake version 3.15+
sudo apt install build-essential cmake pkg-config

# SoapySDR version 0.8+. Without it only the C / C++ library is built
sudo apt install libsoapysdr-dev soapysdr-tools

# Raspberry Pi 5 only. Without it the build works, but the Pi 5 cannot receive or transmit I/Q
sudo apt install libpio-dev
```

Now to compile we use `cmake` as follows, in this folder (`software/libcariboulite`):

```
# create the building directory to contain 
# compilation / linking artifacts
mkdir -p build

# goto the build directory
cd build

# tell cmake to create the Makefiles 
# according to the code in the parent directory
cmake ../

# build the code (this will take about 30 seconds @ RPi4)
make

# install the package in your Linux 
# environment (including SoapyAPIs)
sudo make install
sudo ldconfig
```

To remove it again, run this in the same `build` directory:
```
sudo xargs rm -f < install_manifest.txt
```

The board also needs the right system settings, see the [main README](../../README.md). The Raspberry Pi 4 and older also need the [SMI driver](../../driver/README.md).

# License
<a rel="license" href="http://creativecommons.org/licenses/by/4.0/"><img alt="Creative Commons License" style="border-width:0" src="https://i.creativecommons.org/l/by/4.0/88x31.png" /></a><br />This work is licensed under a <a rel="license" href="http://creativecommons.org/licenses/by/4.0/">Creative Commons Attribution 4.0 International License</a>.