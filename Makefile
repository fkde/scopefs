ifneq ($(wildcard /usr/lib/rust-1.91/bin/cargo),)
export PATH := /usr/lib/rust-1.91/bin:$(PATH)
endif
SCOPEFS_SETUP_SAMBA ?= OFF
.PHONY: bootstrap build run test test-integration package verify-package clean install stage
bootstrap:
	@dpkg-checkbuilddeps
	cargo fetch --locked
build:
	cargo build --workspace --release --frozen
	cmake -S desktop -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DSCOPEFS_SETUP_SAMBA=$(SCOPEFS_SETUP_SAMBA)
	cmake --build build --parallel 3
	cp target/release/scopefs-qa target/release/scopefs-tools build/
run: build
	scripts/run-dev
test:
	cargo test --frozen --workspace
	cmake -S desktop -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DSCOPEFS_SETUP_SAMBA=$(SCOPEFS_SETUP_SAMBA)
	cmake --build build --parallel 3
	QT_QPA_PLATFORM=$${SCOPEFS_TEST_QPA:-offscreen} ctest --test-dir build --output-on-failure
test-integration:
	scripts/demo
install:
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++20 -O2 -Wall -Wextra -fPIE -pie -Wl,-z,relro,-z,now $(LDFLAGS) -o build/bind445 samba/bind445.cpp
	install -Dm755 target/release/scopefs-setup $(DESTDIR)/usr/lib/scopefs/setup
	install -Dm755 target/release/platform-init $(DESTDIR)/usr/lib/scopefs/platform-init
	install -Dm755 build/bind445 $(DESTDIR)/usr/lib/scopefs/bind445
	target/release/scopefs-tools licenses >build/THIRD-PARTY.txt
	install -Dm644 -t $(DESTDIR)/usr/share/doc/scopefs/docs docs/ipc.md docs/security.md docs/volumes.md
	install -Dm644 -t $(DESTDIR)/usr/share/doc/scopefs/docs/screenshots docs/screenshots/*.png
	install -Dm644 build/THIRD-PARTY.txt $(DESTDIR)/usr/share/doc/scopefs/THIRD-PARTY.txt
	install -Dm755 -t $(DESTDIR)/usr/bin build/scopefs target/release/scopefsctl target/release/scopefsd target/release/scopefs-platform
	install -Dm644 -t $(DESTDIR)/usr/share/scopefs/samba samba/Containerfile samba/smb.conf
	install -Dm644 samba/scopefs-platform.service $(DESTDIR)/usr/lib/systemd/user/scopefs-platform.service
	install -Dm644 desktop/scopefs.desktop $(DESTDIR)/usr/share/applications/scopefs.desktop
	install -Dm644 desktop/scopefs.svg $(DESTDIR)/usr/share/icons/hicolor/scalable/apps/scopefs.svg
package:
	dpkg-buildpackage -us -uc -b
	mkdir -p dist
	cp ../scopefs_$(shell dpkg-parsechangelog -SVersion)_$(shell dpkg --print-architecture).deb dist/
	cd dist && f=scopefs_$(shell dpkg-parsechangelog -SVersion)_$(shell dpkg --print-architecture).deb && sha256sum $$f > $$f.sha256
verify-package:
	scripts/verify-package dist/scopefs_$(shell dpkg-parsechangelog -SVersion)_$(shell dpkg --print-architecture).deb
clean:
	cargo clean
	cmake -E remove_directory build
	dh_clean
