"""Check the compiled Agntora-only service tables. Run with ESP-IDF Python."""
from pathlib import Path
import sys
from uuid import UUID
from elftools.elf.elffile import ELFFile

if not __debug__:
    raise SystemExit("Assertions must be enabled")

if sys.argv[1:] not in [[], ["--test"]]:
    raise SystemExit("Usage: python tests/check_gatt.py [--test]")
test = "--test" in sys.argv
build = Path(__file__).resolve().parents[1] / ("build-ble-test" if test else "build")
cfg = (build / "config/sdkconfig.h").read_text()
assert ("#define CONFIG_BEAN_BLE_TEST 1" in cfg) == test
assert ("#define CONFIG_BT_NIMBLE_SECURITY_ENABLE 1" in cfg) != test
assert ("#define CONFIG_BT_NIMBLE_NVS_PERSIST 1" in cfg) != test
assert ("#define CONFIG_BEAN_A4_WIFI 1" in cfg) != test
for flag in ("ESPTOOLPY_FLASHSIZE_4MB", "RTC_CLK_SRC_EXT_CRYS", "PM_ENABLE",
             "BT_CTRL_MODEM_SLEEP", "FREERTOS_USE_TICKLESS_IDLE"):
    assert f"#define CONFIG_{flag} 1" in cfg, flag
fw = (build / "BeanC3.bin").read_bytes()
assert b"Bean-A4-0.5.3" in fw
assert (b"OPEN TEST" in fw) == test
assert all(UUID(f"6e40000{i}-b5a3-f393-e0a9-e50e24dcca9e").bytes[::-1] in fw for i in (1,2,3))
print(build.name, len(fw), "bytes")
with (build / "BeanC3.elf").open("rb") as f:
    elf = ELFFile(f)
    assert elf.elfclass == 32 and elf.little_endian
    symtab = elf.get_section_by_name(".symtab")
    assert not symtab.get_symbol_by_name("ble_svc_gatt_init")
    assert not symtab.get_symbol_by_name("legacy_services")
    symbols = {}
    for key in ("services", "ble_svc_gap_defs", "nus_chars", "gatt_chars"):
        sym, = symtab.get_symbol_by_name(key)
        symbols[key] = (sym["st_value"], sym["st_size"])
    # ESP-IDF 5.5.4 NimBLE, ESP32-C3 ABI
    assert symbols["nus_chars"][1] == 3 * 32 and symbols["services"][1] == 3 * 16
    sections = [(s["sh_addr"], s.data()) for s in elf.iter_sections()
                if s["sh_addr"] and s["sh_type"] == "SHT_PROGBITS"]


def read(address, size):
    for base, data in sections:
        if base <= address and address + size <= base + len(data):
            return data[address-base:address-base+size]
    raise ValueError(hex(address))


def word(p):
    return int.from_bytes(read(p, 4), "little")


def uuid(p):
    kind = read(p, 1)[0]
    if kind == 16:
        return read(p + 2, 2)[::-1].hex()
    assert kind == 128
    return str(UUID(bytes=read(p + 1, 16)[::-1]))


found = {}
for key in ("ble_svc_gap_defs", "services"):
    start, size = symbols[key]
    for svc in range(start, start + size - 16, 16):
        assert read(svc, 1) == b"\x01"
        name = uuid(word(svc + 4))
        assert name not in found
        chars = found[name] = []
        p = word(svc + 12)
        while word(p):
            chars.append((uuid(word(p)), word(p + 16)))
            p += 32
        print(name, chars)


def nus(index):
    return f"6e40000{index}-b5a3-f393-e0a9-e50e24dcca9e"


assert set(found) == {"1800", "1801", nus(1)}
assert all(flags == 2 for _, flags in found["1800"])
assert found["1801"] == [("2b3a", 2)]
assert found[nus(1)] == [(nus(2), 0x0c if test else 0x300c), (nus(3), 0x10)]
print("PASS: only NUS has write/notify, no 2B29, 2A05 or FFF0 in the compiled tables")
