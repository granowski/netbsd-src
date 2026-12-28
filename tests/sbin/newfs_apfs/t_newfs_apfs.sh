# $NetBSD$
#
# Image-based tests for newfs_apfs. Each test formats a regular file
# and checks the bytes written to it. No root access is required.
#
# newfs_apfs always writes an APFS partition inside a GUID Partition Table.
# On a blank target the partition starts at sector 40 (byte 20480) and ends
# on a multiple of 8 sectors, at or before the last usable sector
# (total sectors - 34). Block N of the container is at byte 20480 + 4096 * N.
#

LC_ALL=C
export LC_ALL
SENTINEL_OCT='\245'
MIB=1048576
PART_OFF=20480
GPT_GUID_APFS="ef57347c0000aa11aa1100306543ecac"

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

# get_at <image> <offset> <length>
#	Print length bytes at offset as lowercase hex.
get_at()
{
	od -An -v -tx1 -j "$2" -N "$3" "$1" | tr -d ' \n'
}

# check_at <image> <offset> <hex>
#	Compare the bytes at offset with the expected hex string.
check_at()
{
	local img=$1 off=$2 want=$3 got

	got=$(get_at "$img" "$off" $((${#want} / 2)))
	[ "$got" = "$want" ] ||
	    atf_fail "bytes at offset $off are $got, expected $want"
}

# cblock <n>
#	Byte offset of container block n.
cblock()
{
	echo $((PART_OFF + 4096 * $1))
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

# find_vsb <image>
#	Print the container block number of the volume superblock (magic APSB
#	at offset 32), or fail the test if there is none in the first blocks.
find_vsb()
{
	local img=$1 n=0

	while [ $n -lt 256 ]; do
		if [ "$(get_at "$img" $(( $(cblock $n) + 32 )) 4)" = "41505342" ]
		then
			echo $n
			return 0
		fi
		n=$((n + 1))
	done
	atf_fail "no volume superblock found in $img"
}

# has_hex <image> <hex>
#	Succeed if the hex byte string occurs in the image at a byte boundary.
has_hex()
{
	od -An -v -tx1 "$1" | tr -d ' \n' | grep -q "$2"
}

atf_test_case gpt_layout
gpt_layout_head()
{
	atf_set "descr" "Format a blank image and check the GPT"
}
gpt_layout_body()
{
	local total=$(( (MIB + 65536) / 512 ))
	local parts=$(( (total - 73) / 8 * 8 ))

	make_image img $((MIB + 65536))

	atf_check -s exit:0 -o match:"Created GPT" -o match:"$((parts / 8)) blocks" \
	    newfs_apfs img
	# Protective MBR: type 0xee, boot signature 0x55 0xaa.
	check_at img 450 "ee"
	check_at img 510 "55aa"
	# Primary GPT header, partition entry and backup header.
	check_at img 512 "4546492050415254"
	check_at img $((512 * (total - 1))) "4546492050415254"
	check_at img 1024 "${GPT_GUID_APFS}"
	check_at img $((1024 + 32)) "$(le_bytes 40 8)"
	check_at img $((1024 + 40)) "$(le_bytes $((40 + parts - 1)) 8)"
}

atf_test_case container_fields
container_fields_head()
{
	atf_set "descr" "Check the container superblock fields macOS relies on"
}
container_fields_body()
{
	make_image img $((MIB + 65536))
	atf_check -s exit:0 -o ignore newfs_apfs img

	local sb=$(cblock 2)
	check_at img $((sb + 32)) "4e585342"			# NXSB
	check_at img $((sb + 36)) "$(le_bytes 4096 4)"
	check_at img $((sb + 64)) "$(le_bytes 2 8)"		# incompat v2
	check_at img $((sb + 152)) "$(le_bytes 1024 8)"		# spaceman
	check_at img $((sb + 168)) "$(le_bytes 1025 8)"		# reaper
	check_at img $((sb + 184)) "$(le_bytes 1026 8)"		# volume oid
	check_at img $((sb + 1312)) "$(le_bytes 34360000513 8)"	# ephemeral info
	# The superblock type is ephemeral, as macOS writes it.
	check_at img $((sb + 24)) "$(le_bytes $((0x80000001)) 4)"
}

atf_test_case block0_matches_ring
block0_matches_ring_head()
{
	atf_set "descr" "Block 0 is a copy of the newest ring superblock"
}
block0_matches_ring_body()
{
	make_image img $((MIB + 65536))
	atf_check -s exit:0 -o ignore newfs_apfs img

	dd if=img bs=4096 skip=$((PART_OFF / 4096)) count=1 \
	    of=block0 2>/dev/null
	dd if=img bs=4096 skip=$((PART_OFF / 4096 + 2)) count=1 \
	    of=block2 2>/dev/null
	atf_check -s exit:0 cmp block0 block2
}

atf_test_case minimum_size
minimum_size_head()
{
	atf_set "descr" "Format the smallest accepted image"
}
minimum_size_body()
{
	# 40 sectors before the partition, 2048 for 256 blocks, 34 after.
	make_image img $((2122 * 512))

	atf_check -s exit:0 -o match:"256 blocks" newfs_apfs img
	check_at img $(( $(cblock 0) + 40 )) "$(le_bytes 256 8)"
}

atf_test_case odd_size_plus_1
odd_size_plus_1_head()
{
	atf_set "descr" "Trailing bytes past the last sector are left alone"
}
odd_size_plus_1_body()
{
	make_image img $((MIB + 65536 + 1))

	atf_check -s exit:0 -o match:"Created APFS container" newfs_apfs img
	check_tail img $((MIB + 65536)) 1
}

atf_test_case odd_size_plus_511
odd_size_plus_511_head()
{
	atf_set "descr" "A partial last sector is not used"
}
odd_size_plus_511_body()
{
	make_image img $((MIB + 65536 + 511))

	atf_check -s exit:0 -o match:"Created APFS container" newfs_apfs img
	check_tail img $((MIB + 65536)) 511
	check_at img $((512 * ((MIB + 65536) / 512 - 1))) "4546492050415254"
}

atf_test_case reformat_keeps_gpt
reformat_keeps_gpt_head()
{
	atf_set "descr" "Formatting again reuses the existing APFS partition"
}
reformat_keeps_gpt_body()
{
	local guid

	make_image img $((MIB + 65536))
	atf_check -s exit:0 -o match:"Created GPT" newfs_apfs img
	guid=$(get_at img $((512 + 56)) 16)

	atf_check -s exit:0 -o not-match:"Created GPT" \
	    -o match:"Created APFS container" newfs_apfs -v Second img
	check_at img $((512 + 56)) "$guid"
	check_at img $(( $(cblock 0) + 32 )) "4e585342"
}

atf_test_case refuse_mbr
refuse_mbr_head()
{
	atf_set "descr" "Refuse an image that has an MBR partition table"
}
refuse_mbr_body()
{
	make_image img $((MIB + 65536))
	printf '\203' | dd of=img bs=1 seek=450 conv=notrunc 2>/dev/null
	printf '\125\252' | dd of=img bs=1 seek=510 conv=notrunc 2>/dev/null
	cp img saved

	atf_check -s exit:1 -e match:"MBR partition table" newfs_apfs img
	atf_check -s exit:0 cmp img saved
}

atf_test_case custom_volname
custom_volname_head()
{
	atf_set "descr" "Format with a custom volume name"
}
custom_volname_body()
{
	make_image img $((MIB + 65536))

	atf_check -s exit:0 -o match:'volume "Test"' newfs_apfs -v Test img
}

atf_test_case too_small
too_small_head()
{
	atf_set "descr" "Reject an image that cannot hold a GPT and 256 blocks"
}
too_small_body()
{
	make_image img $((2121 * 512))
	cp img saved

	atf_check -s exit:1 -e match:"too small" newfs_apfs img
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

	atf_check -s exit:1 -e match:"too small" newfs_apfs img
	atf_check -s exit:0 test ! -s img
}

atf_test_case empty_volname
empty_volname_head()
{
	atf_set "descr" "Reject an empty volume name and leave the image unchanged"
}
empty_volname_body()
{
	make_image img $((MIB + 65536))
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
	make_image img $((MIB + 65536))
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

atf_test_case default_case_insensitive
default_case_insensitive_head()
{
	atf_set "descr" "Without -s the volume is case-insensitive (0x1)"
}
default_case_insensitive_body()
{
	local vsb

	make_image img $((MIB + 65536))
	atf_check -s exit:0 -o match:'with volume "Untitled"' newfs_apfs img
	vsb=$(find_vsb img)
	check_at img $(( $(cblock $vsb) + 56 )) "$(le_bytes 1 8)"
	# The root and private-dir directory records: key word, then the name.
	has_hex img "05e471b6726f6f7400" || atf_fail "root record not found"
	has_hex img "0c8ca6ac707269766174652d64697200" ||
	    atf_fail "private-dir record not found"
}

atf_test_case case_sensitive
case_sensitive_head()
{
	atf_set "descr" "-s writes a case-sensitive volume (incompatible 0x8)"
}
case_sensitive_body()
{
	local vsb

	make_image img $((MIB + 65536))
	atf_check -s exit:0 -o match:"case-sensitive volume" newfs_apfs -s img
	vsb=$(find_vsb img)
	check_at img $(( $(cblock $vsb) + 56 )) "$(le_bytes 8 8)"
	# Features (offset 40) and read-only compatible features (48) are
	# the same as for a case-insensitive volume.
	check_at img $(( $(cblock $vsb) + 40 )) "$(le_bytes 2 8)"
	check_at img $(( $(cblock $vsb) + 48 )) "$(le_bytes 0 8)"
	# The container superblock is unchanged by -s.
	check_at img $(( $(cblock 2) + 32 )) "4e585342"
	check_at img $(( $(cblock 2) + 64 )) "$(le_bytes 2 8)"
	check_at img $(( $(cblock 2) + 24 )) "$(le_bytes $((0x80000001)) 4)"
	# Lower-case names hash the same on both volume kinds.
	has_hex img "05e471b6726f6f7400" || atf_fail "root record not found"
	has_hex img "0c8ca6ac707269766174652d64697200" ||
	    atf_fail "private-dir record not found"
}

atf_test_case case_sensitive_volname
case_sensitive_volname_head()
{
	atf_set "descr" "-s and -v work together, in either order"
}
case_sensitive_volname_body()
{
	local vsb

	make_image img $((MIB + 65536))
	atf_check -s exit:0 -o match:'case-sensitive volume "Data"' \
	    newfs_apfs -s -v Data img
	vsb=$(find_vsb img)
	check_at img $(( $(cblock $vsb) + 56 )) "$(le_bytes 8 8)"

	make_image img2 $((MIB + 65536))
	atf_check -s exit:0 -o match:'case-sensitive volume "Data"' \
	    newfs_apfs -v Data -s img2
	vsb=$(find_vsb img2)
	check_at img2 $(( $(cblock $vsb) + 56 )) "$(le_bytes 8 8)"
}

atf_test_case reformat_switches_kind
reformat_switches_kind_head()
{
	atf_set "descr" "Reformatting changes the volume kind"
}
reformat_switches_kind_body()
{
	local vsb

	make_image img $((MIB + 65536))
	atf_check -s exit:0 -o ignore newfs_apfs -s img
	vsb=$(find_vsb img)
	check_at img $(( $(cblock $vsb) + 56 )) "$(le_bytes 8 8)"

	atf_check -s exit:0 -o ignore newfs_apfs img
	vsb=$(find_vsb img)
	check_at img $(( $(cblock $vsb) + 56 )) "$(le_bytes 1 8)"

	atf_check -s exit:0 -o ignore newfs_apfs -s img
	vsb=$(find_vsb img)
	check_at img $(( $(cblock $vsb) + 56 )) "$(le_bytes 8 8)"
}

atf_test_case bad_option
bad_option_head()
{
	atf_set "descr" "An unknown option prints the usage, including -s"
}
bad_option_body()
{
	make_image img $((MIB + 65536))
	atf_check -s exit:1 -e match:"usage: newfs_apfs \\[-s\\]" \
	    newfs_apfs -x img
}

# find_sm <image>
#	Print the container block number of the space manager (object type
#	0x80000005 at offset 24) in the checkpoint data ring, or fail.
find_sm()
{
	local img=$1 n=1

	while [ $n -lt 512 ]; do
		if [ "$(get_at "$img" $(( $(cblock $n) + 24 )) 4)" = "05000080" ]
		then
			echo $n
			return 0
		fi
		n=$((n + 1))
	done
	atf_fail "no space manager found in $img"
}

atf_test_case fq_limit_scales
fq_limit_scales_head()
{
	atf_set "descr" "The main free queue node limit follows the size"
}
fq_limit_scales_body()
{
	local sm

	# macOS writes 213 for a 482806 block container (15 chunks) and the
	# kernel rejected a fixed 512 there. A sparse file stands in for the
	# 2 GB disk.
	dd if=/dev/null of=img bs=1048576 seek=1886 2>/dev/null
	atf_check -s exit:0 -o match:"482806 blocks" newfs_apfs img
	sm=$(find_sm img)
	# sm_fq[1].sfq_tree_node_limit is at byte 200 + 40 + 24 of the block.
	check_at img $(( $(cblock $sm) + 264 )) "$(le_bytes 213 2)"

	# One chunk or fewer: 15, as on the 250 MB macOS disk.
	rm -f img
	dd if=/dev/null of=img bs=1048576 seek=130 2>/dev/null
	atf_check -s exit:0 -o ignore newfs_apfs img
	sm=$(find_sm img)
	check_at img $(( $(cblock $sm) + 264 )) "$(le_bytes 15 2)"
}

atf_init_test_cases()
{
	atf_add_test_case fq_limit_scales
	atf_add_test_case gpt_layout
	atf_add_test_case default_case_insensitive
	atf_add_test_case case_sensitive
	atf_add_test_case case_sensitive_volname
	atf_add_test_case reformat_switches_kind
	atf_add_test_case bad_option
	atf_add_test_case container_fields
	atf_add_test_case block0_matches_ring
	atf_add_test_case minimum_size
	atf_add_test_case odd_size_plus_1
	atf_add_test_case odd_size_plus_511
	atf_add_test_case reformat_keeps_gpt
	atf_add_test_case refuse_mbr
	atf_add_test_case custom_volname
	atf_add_test_case too_small
	atf_add_test_case zero_length
	atf_add_test_case empty_volname
	atf_add_test_case overlong_volname
	atf_add_test_case missing_device
	atf_add_test_case nonexistent_device
}
