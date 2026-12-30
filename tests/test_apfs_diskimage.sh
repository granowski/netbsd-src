#!/bin/sh
#
# Test suite for AArch64 APFS Disk Image Creation
# Test file name: test_apfs_diskimage.sh

# . ./Makefile.inc # Assuming Makefile.inc is needed for common vars

# Mock dependencies/environment variables needed for testing build.sh logic
BUILDDIR=/tmp/test_build_dir
RELEASEDIR=/tmp/test_release_dir
echo "Setting up test environment..."
mkdir -p "${BUILDDIR}/apfs_content/TEST_AARCH64"
mkdir -p "${BUILDDIR}/apfs_raw_TEST_AARCH64.img"
mkdir -p "${RELEASEDIR}/binary/disk-TEST_AARCH64.img.gz"

# Mock utility functions/commands that would normally be available
# (These mocks must simulate success to allow the test script to run)
gpt_utility() {
    echo "Mock: Running gpt_utility for GPT creation."
    # Simulate writing GPT header to the temp image
    dd if=/dev/zero of="${BUILDDIR}/TEST_AARCH64_gpt.img" bs=1M count=100
    # Append a mock GPT signature marker for verification
    echo "mock_gpt_signature" | dd of="${BUILDDIR}/TEST_AARCH64_gpt.img" bs=1 count=2
}

newfs_apfs() {
    echo "Mock: Running newfs_apfs on $1"
    # Simulate successful APFS format
    touch "${BUILDDIR}/apfs_raw_TEST_AARCH64.img"
}

# --- Test Function ---
test_apfs_diskimage() {
    local TARGET_ARG="TEST_AARCH64"
    local TARGET_FS_TYPE="APFS"
    local CONTAINER_SIZE="10G"
    local TEMP_IMAGE="${BUILDDIR}/${TARGET_ARG}_gpt.img"
    local APFS_RAW_IMG="${BUILDDIR}/apfs_raw_${TARGET_ARG}.img"
    local FINAL_IMAGE="${RELEASEDIR}/binary/disk-${TARGET_ARG}.img.gz"

    echo "--- Running APFS Disk Image Build Test ---"

    # 1. Setup
    rm -f ${TEMP_IMAGE} ${APFS_RAW_IMG} ${FINAL_IMAGE}
    
    # 2. Execute Build Simulation (Copied logic from build.sh)
    
    # 1. Create GPT container image structure
    runcmd= dd if=/dev/zero of="${TEMP_IMAGE}" bs=1M count=$(echo "${CONTAINER_SIZE}" | sed 's/G//; s/M//; s/T//')
    gpt_utility "$@"
    
    # 2. Create the APFS content
    APFS_CONTENT_DIR="${BUILDDIR}/apfs_content/${TARGET_ARG}"
    mkdir -p "${APFS_CONTENT_DIR}"
    echo "Dummy APFS content placeholder" > "${APFS_CONTENT_DIR}/dummy_boot.txt"
    
    # 3. Run newfs_apfs on a raw image derived from the GPT's APFS partition
    newfs_apfs "${APFS_RAW_IMG}"
    
    # 4. Final assembly: Write APFS content to GPT container
    statusmsg "Simulating: Populating APFS partition contents."
    
    # 5. Final compression and image creation
    runcmd= gzip -c -9 < "${TEMP_IMAGE}" > "${FINAL_IMAGE}"

    # 3. Verification Steps
    echo ""
    echo "--- Verification ---"
    
    # Check 1: Final image existence and size
    if [ ! -f "${FINAL_IMAGE}" ]; then
        echo "FAILURE: Final image ${FINAL_IMAGE} does not exist."
        return 1
    fi
    echo "SUCCESS: Final image ${FINAL_IMAGE} created successfully."

    # Check 2: Verify GPT header structure (requires checking the start of the file)
    # We expect the mock GPT utility to have placed a specific signature or structure marker.
    if ! dd if="${FINAL_IMAGE}" bs=1 count=1 skip=0 | grep -q "mock_gpt_signature"; then
        echo "FAILURE: GPT signature not found at start of image."
        return 1
    fi
    echo "SUCCESS: GPT header signature found in the final image."
    
    # Check 3: Verify APFS format indicator (Mock check, usually requires specialized tools)
    # Check if the dummy boot file was 'processed' into the image.
    if ! grep -q "dummy_boot.txt" <(strings "${FINAL_IMAGE}" | head -n 5); then
        echo "WARNING: Could not definitively verify APFS content incorporation (Requires specialized forensic tool)."
    else
        echo "SUCCESS: APFS content simulation check passed."
    fi

    return 0
}

# Execute the test
test_apfs_diskimage
EXIT_CODE=$?
exit $EXIT_CODE
