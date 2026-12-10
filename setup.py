import os

from setuptools import Extension, setup

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "src", "textclean")
DATA = os.path.join(HERE, "build_data")

# -march=native maximises throughput on the build/run host (the acceptance
# target). Override with TC_ARCH (e.g. TC_ARCH=x86-64) for a portable build.
ARCH = os.environ.get("TC_ARCH", "native")

ext = Extension(
    "textclean._ext",
    sources=[
        os.path.join(SRC, "module.c"),
        os.path.join(SRC, "nfc.c"),
        os.path.join(DATA, "nfc_tables.c"),
    ],
    include_dirs=[SRC, DATA],
    extra_compile_args=["-O3", "-std=c11", "-Wall", "-flto",
                        f"-march={ARCH}", "-fno-plt"],
    extra_link_args=["-flto", f"-march={ARCH}"],
)

setup(
    name="textclean",
    version="1.0.0",
    description="High-performance, dependency-free web text cleaning "
                "(UTF-8 lenient decode, control/ZWJ filtering, NFC).",
    package_dir={"": "src"},
    packages=["textclean"],
    ext_modules=[ext],
    python_requires=">=3.12",
)
