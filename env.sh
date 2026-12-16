# ESP-IDF 环境（每台机器路径固定，/tmp 会被清空，所以放在工程目录里）
export IDF_PATH=/home/user/esp/x/esp-idf-v5.4.1
export IDF_TOOLS_PATH=/home/user/esp/tools
export IDF_PYTHON_ENV_PATH=/home/user/.espressif/python_env/idf5.4_py3.12_env
export ESP_ROM_ELF_DIR=/home/user/esp/tools/tools/esp-rom-elfs/20241011/
export PATH=/home/user/esp/tools/tools/xtensa-esp-elf/esp-14.2.0_20241119/xtensa-esp-elf/bin:$IDF_PATH/tools:$IDF_PYTHON_ENV_PATH/bin:$PATH
