# $NetBSD$
#
# Image-based tests for newfs_apfs. Each test formats a regular file
# and checks the bytes written to it. No root access is required.
#

LC_ALL=C
export LC_ALL
SENTINEL_OCT='\245'
MIB=1048576

# make_image <path> <bytes>
#	Create a file of the given size filled with the sentinel byte.
make_image()
{
	local path=$1 bytes=$2

	dd if=/dev/zero bs=1024 count=$((bytes / 1024)) 2>/dev/null |
	    tr '\000' "${SENTINEL_OCT}" > "$path"
	dd if=/dev/zero bs=1 count=$((bytes % 1024)) 2>/dev/null |
	    tr '\000' "${SENTINEL_OCT}" >> "$path"
}

# le_bytes <value> <count>
#	Print value as count little-endian bytes in lowercase hex.
le_bytes()
{
	local value=$1 count=$2 i=0 hex=""

	while [ $i -lt $count ]; do
		hex="${hex}$(printf '%02x' $(( (value >> (8 * i)) & 255 )))"
		i=$((i + 1))
	done
	echo "$hex"
}

# check_at <image> <offset> <hex>
#	Compare the bytes at offset with the expected hex string.
check_at()
{
	local img=$1 off=$2 want=$3 got

	got=$(od -An -v -tx1 -j "$off" -N $((${#want} / 2)) "$img" |
	    tr -d ' \n')
	[ "$got" = "$want" ] ||
	    atf_fail "bytes at offset $off are $got, expected $want"
}

# check_tail <image> <offset> <length>
#	Check that length bytes from offset still hold the sentinel.
check_tail()
{
	local img=$1 off=$2 len=$3 total others

	total=$(tail -c +$((off + 1)) "$img" | head -c "$len" | wc -c |
	    tr -d ' ')
	others=$(tail -c +$((off + 1)) "$img" | head -c "$len" |
	    tr -d "${SENTINEL_OCT}" | wc -c | tr -d ' ')
	[ "$total" -eq "$len" ] ||
	    atf_fail "tail at $off has $total bytes, expected $len"
	[ "$others" -eq 0 ] ||
	    atf_fail "$others bytes past offset $off were modified"
}

atf_test_case exact_1mib
exact_1mib_head()
{
	atf_set "descr" "Format an exact 1 MiB image"
}
exact_1mib_body()
{
	make_image img ${MIB}

	atf_check -s exit:0 -o match:"256 blocks" -o not-match:"ignoring" \
	    newfs_apfs img
	check_at img 32 "4e585342"
	check_at img 40 "$(le_bytes 256 8)"
}

atf_test_case odd_size_1mib_plus_1
odd_size_1mib_plus_1_head()
{
	atf_set "descr" "Format a 1 MiB + 1 byte image"
}
odd_size_1mib_plus_1_body()
{
	make_image img $((MIB + 1))

	atf_check -s exit:0 -o match:"256 blocks" \
	    -o match:"ignoring 1 trailing bytes" newfs_apfs img
	check_at img 40 "$(le_bytes 256 8)"
	check_tail img ${MIB} 1
}

atf_test_case odd_size_1mib_plus_4095
odd_size_1mib_plus_4095_head()
{
	atf_set "descr" "Format a 1 MiB + 4095 byte image"
}
odd_size_1mib_plus_4095_body()
{
	make_image img $((MIB + 4095))

	atf_check -s exit:0 -o match:"256 blocks" \
	    -o match:"ignoring 4095 trailing bytes" newfs_apfs img
	check_at img 40 "$(le_bytes 256 8)"
	check_tail img ${MIB} 4095
}

atf_test_case odd_size_4mib_plus_512
odd_size_4mib_plus_512_head()
{
	atf_set "descr" "Format a 4 MiB + 512 byte image"
}
odd_size_4mib_plus_512_body()
{
	make_image img $((4 * MIB + 512))

	atf_check -s exit:0 -o match:"1024 blocks" \
	    -o match:"ignoring 512 trailing bytes" newfs_apfs img
	check_at img 40 "$(le_bytes 1024 8)"
	check_tail img $((4 * MIB)) 512
}

atf_test_case custom_volname
custom_volname_head()
{
	atf_set "descr" "Format with a custom volume name"
}
custom_volname_body()
{
	make_image img ${MIB}

	atf_check -s exit:0 -o match:'volume "Test"' newfs_apfs -v Test img
}

atf_test_case too_small_1mib_minus_1
too_small_1mib_minus_1_head()
{
	atf_set "descr" "Reject a 1 MiB - 1 byte image and leave it unchanged"
}
too_small_1mib_minus_1_body()
{
	make_image img $((MIB - 1))
	cp img saved

	atf_check -s exit:1 -e match:"target is too small: need at least 256 APFS blocks" \
	    newfs_apfs img
	atf_check -s exit:0 cmp img saved
}

atf_test_case zero_length
zero_length_head()
{
	atf_set "descr" "Reject a zero-length image and leave it empty"
}
zero_length_body()
{
	make_image img 0

	atf_check -s exit:1 -e match:"target is too small" newfs_apfs img
	atf_check -s exit:0 test ! -s img
}

atf_test_case empty_volname
empty_volname_head()
{
	atf_set "descr" "Reject an empty volume name and leave the image unchanged"
}
empty_volname_body()
{
	make_image img ${MIB}
	cp img saved

	atf_check -s exit:1 -e match:"volume name must contain 1 to 255 bytes" \
	    newfs_apfs -v "" img
	atf_check -s exit:0 cmp img saved
}

atf_test_case overlong_volname
overlong_volname_head()
{
	atf_set "descr" "Reject a 256-character volume name and leave the image unchanged"
}
overlong_volname_body()
{
	make_image img ${MIB}
	cp img saved
	name=$(printf '%0256d' 0)

	atf_check -s exit:1 -e match:"volume name must contain 1 to 255 bytes" \
	    newfs_apfs -v "${name}" img
	atf_check -s exit:0 cmp img saved
}

atf_test_case missing_device
missing_device_head()
{
	atf_set "descr" "Reject a missing device argument with a usage message"
}
missing_device_body()
{
	atf_check -s exit:1 -e match:"usage:" newfs_apfs
}

atf_test_case nonexistent_device
nonexistent_device_head()
{
	atf_set "descr" "Reject a nonexistent device path"
}
nonexistent_device_body()
{
	atf_check -s exit:1 -e match:"cannot open" newfs_apfs no-such-device
}

atf_init_test_cases()
{
	atf_add_test_case exact_1mib
	atf_add_test_case odd_size_1mib_plus_1
	atf_add_test_case odd_size_1mib_plus_4095
	atf_add_test_case odd_size_4mib_plus_512
	atf_add_test_case custom_volname
	atf_add_test_case too_small_1mib_minus_1
	atf_add_test_case zero_length
	atf_add_test_case empty_volname
	atf_add_test_case overlong_volname
	atf_add_test_case missing_device
	atf_add_test_case nonexistent_device
}
