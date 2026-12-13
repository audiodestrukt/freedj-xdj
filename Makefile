all:
	$(MAKE) -C cdj2000 BOARD=xdj1000mk2
test:
	$(MAKE) -C cdj2000 BOARD=xdj1000mk2 test
# The web installer and its payload files, against a simulated deck (Node only).
test-web:
	node --test host/test_web_installer.mjs
.PHONY: all test test-web
