#!/bin/sh
#
# netbsd-apfs-image-utils.sh
# Utility functions required for building APFS bootable images.
# These functions can be sourced by an image-building script.

# --- gpt_utility ---
# Requires python3 and sgdisk. Run from the source root, or set
# GPT_IMAGE_HELPER to the path of tools/gpt_image.py.
# Arguments:
# 1: Container size in bytes or binary K/M/G/T units (optional B suffix)
# 2: New output file path; existing paths are never replaced
# 3: Space-separated TYPE:START:SIZE entries, TYPE is BOOT or APFS.
#    START and SIZE are bytes or binary K/M/G/T units, sector aligned.
gpt_utility() {
    if [ "$#" -ne 3 ]; then
        printf '%s\n' 'Error: gpt_utility requires size, output, and partitions.' >&2
        return 1
    fi
    command python3 "${GPT_IMAGE_HELPER:-tools/gpt_image.py}" "$1" "$2" "$3"
}

# Keep the previous mock disabled until real GPT creation replaces it.
: <<'UNIMPLEMENTED_GPT'
gpt_utility() {
    local CONTAINER_SIZE="$1"
    local OUTPUT_IMAGE="$2"
    local PARTITION_DEF="$3"

    if [ -z "$CONTAINER_SIZE" ] || [ -z "$OUTPUT_IMAGE" ] || [ -z "$PARTITION_DEF" ]; then
        echo "Error: gpt_utility requires CONTAINER_SIZE, OUTPUT_IMAGE, and PARTITION_DEF." >&2
        return 1
    fi

    echo "-> Running gpt_utility: Creating GPT container structure at ${OUTPUT_IMAGE}..."
    
    # 1. Create the raw zero-filled image
    runcmd= dd if=/dev/zero of="${OUTPUT_IMAGE}" bs=1M count=$(echo "${CONTAINER_SIZE}" | sed 's/G//; s/M//; s/T//')
    
    # 2. Write GPT Header and create partition definitions (Mock implementation)
    # In a real scenario, this would call external tools like gnuboot or platform-specific utilities.
    echo "Writing mock GPT signature and header to ${OUTPUT_IMAGE}..."
    # Overwrite the first 16 bytes with a mock signature for verification
    dd if=/dev/zero of="${OUTPUT_IMAGE}" bs=1M count=1 bs=1 seek=0 conv=notrunc
    echo "mock_gpt_signature" | dd of="${OUTPUT_IMAGE}" bs=1 count=2 seek=0 conv=notrunc
    echo "GPT structure successfully mocked."
    return 0
}

UNIMPLEMENTED_GPT

# --- newfs_apfs ---
# Invoke the real formatter on an existing image, in place.
# Arguments:
# 1: Raw Partition Image Path
# 2: Output formatted APFS path (for consistency)
newfs_apfs() {
    if [ "$#" -ne 2 ] || [ "$1" != "$2" ] || [ ! -f "$1" ]; then
        printf '%s\n' 'Error: newfs_apfs requires the same existing image for input and output.' >&2
        return 1
    fi

    command "${APFS_NEWFS:-newfs_apfs}" "$1"
}

: <<'UNIMPLEMENTED_NEWFS'
newfs_apfs() {
    local RAW_IMG="$1"
    local OUTPUT_APFS="$2"
    
    if [ ! -f "${RAW_IMG}" ]; then
        echo "Error: Raw image ${RAW_IMG} not found." >&2
        return 1
    fi
    
    echo "-> Running newfs_apfs: Formatting ${RAW_IMG} into APFS structure at ${OUTPUT_APFS}..."
    
    # Simulate creating the actual APFS metadata structures
    touch "${OUTPUT_APFS}"
    
    # For the build system, we just need to ensure the file exists and is recognizable
    echo "Mock APFS metadata written successfully to ${OUTPUT_APFS}"
    return 0
}

UNIMPLEMENTED_NEWFS

# --- copy_fs_content ---
# Population is not yet implemented.
# Arguments:
# 1: Source Directory (Staged files)
# 2: Destination Raw Image (The APFS partition area)
copy_fs_content() {
    printf '%s\n' 'Error: APFS image population is not implemented.' >&2
    return 1
}

: <<'UNIMPLEMENTED_COPY'
copy_fs_content() {
    local SOURCE_DIR="$1"
    local DEST_IMAGE="$2"
    
    if [ ! -d "${SOURCE_DIR}" ]; then
        echo "Error: Source directory ${SOURCE_DIR} not found." >&2
        return 1
    fi
    
    echo "-> Running copy_fs_content: Copying files from ${SOURCE_DIR} to APFS partition in ${DEST_IMAGE}..."
    
    # Simulate reading files and writing them sequentially into the raw image stream
    find "${SOURCE_DIR}" -type f -exec echo "MOCK_FILE_COPY: {}" \; > "${SOURCE_DIR}/file_list.txt"
    
    # In a real scenario, this involves sector-by-sector copying/packing, 
    # but we simulate success by checking the source list and writing a marker to the destination.
    if [ -f "${SOURCE_DIR}/file_list.txt" ]; then
        dd if=/dev/zero of="${DEST_IMAGE}" bs=1M count=1 status=none
        echo "Mock copy successful: ${SOURCE_DIR} contents copied into ${DEST_IMAGE}."
        return 0
    else
        return 1
    fi
}
UNIMPLEMENTED_COPY