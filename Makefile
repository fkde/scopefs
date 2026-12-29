ifneq ($(wildcard /usr/lib/rust-1.91/bin/cargo),)
export PATH := /usr/lib/rust-1.91/bin:$(PATH)
endif
SCOPEFS_SETUP_SAMBA ?= OFF
.PHONY: bootstrap build run test test-integration package verify-package clean install stage
bootstrap:
	@dpkg-checkbuilddeps
	cargo fetch --locked
build:
	cargo build --release --frozen
	cmake -S desktop -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DSCOPEFS_SETUP_SAMBA=$(SCOPEFS_SETUP_SAMBA)
	cmake --build build --parallel 3
run: build
	scripts/run-dev
test:
	python3 -B samba/test_network.py
	python3 -B samba/test_containers.py
	python3 -B packaging/test_setup.py
	cargo test --frozen --workspace
	cmake -S desktop -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DSCOPEFS_SETUP_SAMBA=$(SCOPEFS_SETUP_SAMBA)
	cmake --build build --parallel 3
	QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
test-integration:
	scripts/demo
install:
	$(CC) $(CPPFLAGS) $(CFLAGS) -O2 -Wall -Wextra -fPIE -pie -Wl,-z,relro,-z,now $(LDFLAGS) -o build/bind445 samba/bind445.c
	install -Dm755 packaging/setup $(DESTDIR)/usr/lib/scopefs/setup
	install -Dm755 build/bind445 $(DESTDIR)/usr/lib/scopefs/bind445
	python3 scripts/licenses.py >build/THIRD-PARTY.txt
	install -Dm644 build/THIRD-PARTY.txt $(DESTDIR)/usr/share/doc/scopefs/THIRD-PARTY.txt
	install -Dm755 -t $(DESTDIR)/usr/bin build/scopefs target/release/scopefsctl target/release/scopefsd
	install -Dm644 -t $(DESTDIR)/usr/share/scopefs/samba samba/Containerfile samba/smb.conf samba/platform.py samba/network.py samba/containers.py
	install -Dm755 scripts/scopefs-platform $(DESTDIR)/usr/bin/scopefs-platform
	install -Dm644 samba/scopefs-platform.service $(DESTDIR)/usr/lib/systemd/user/scopefs-platform.service
	install -Dm755 samba/start $(DESTDIR)/usr/share/scopefs/samba/start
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
