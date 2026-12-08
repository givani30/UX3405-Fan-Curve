.PHONY: all test clean
all:
	$(MAKE) -C driver

test:
	PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tests -v
	mkdir -p build
	$(CC) -std=c11 -Wall -Wextra -Werror -I driver tests/test_protocol.c -o build/test-protocol
	./build/test-protocol
	$(CC) -std=c11 -Wall -Wextra -Werror -I driver tests/test_curve_config.c -o build/test-curve-config
	./build/test-curve-config

clean:
	rm -rf build
