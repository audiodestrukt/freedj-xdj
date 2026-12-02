all:
	$(MAKE) -C cdj2000 BOARD=xdj1000mk2
test:
	$(MAKE) -C cdj2000 BOARD=xdj1000mk2 test
.PHONY: all test
