#!/usr/bin/env python3
"""Append an AVB hash footer (algorithm NONE) to an Android boot image.

This is intentionally small and only implements what this project needs:
a hash descriptor for one partition, no signing, no chain partition.
"""
import argparse
import hashlib
import os
import struct
import sys

AVB_MAGIC = b"AVB0"
FOOTER_MAGIC = b"AVBf"
AVB_VERSION_MAJOR = 1
AVB_VERSION_MINOR = 0
AVB_ALGORITHM_NONE = 0
AVB_HASH_ALGORITHM = b"sha256"
AVB_RELEASE_STRING = b"avbtool 1.4.0"


def align_up(n, a):
    return (n + a - 1) // a * a


def make_hash_descriptor(image_size, image_digest, salt, partition_name):
    name = partition_name.encode()
    fixed = struct.pack(
        ">QQQ32sIIII60s",
        2,  # AVB_HASH_DESCRIPTOR_TAG
        0,  # num_bytes_following, filled below
        image_size,
        AVB_HASH_ALGORITHM.ljust(32, b"\0"),
        len(name),
        len(salt),
        len(image_digest),
        0,  # flags
        b"\0" * 60,
    )
    desc = fixed + name + salt + image_digest
    desc = desc.ljust(align_up(len(desc), 8), b"\0")
    # num_bytes_following is everything after tag + size.
    desc = desc[:8] + struct.pack(">Q", len(desc) - 16) + desc[16:]
    return desc


def make_vbmeta(desc):
    desc_size = len(desc)
    aux_size = align_up(desc_size, 64)
    aux = desc.ljust(aux_size, b"\0")

    header = struct.pack(
        ">4sIIQQIQQQQQQQQQQQII48s80s",
        AVB_MAGIC,
        AVB_VERSION_MAJOR,
        AVB_VERSION_MINOR,
        0,            # auth_block_size
        aux_size,     # aux_block_size
        AVB_ALGORITHM_NONE,
        0,            # hash_offset
        0,            # hash_size
        0,            # signature_offset
        0,            # signature_size
        desc_size,    # public_key_offset (no key)
        0,            # public_key_size
        desc_size,    # public_key_metadata_offset
        0,            # public_key_metadata_size
        0,            # descriptors_offset
        desc_size,    # descriptors_size
        0,            # rollback_index
        0,            # flags
        0,            # rollback_index_location
        AVB_RELEASE_STRING.ljust(48, b"\0"),
        b"\0" * 80,
    )
    assert len(header) == 256, len(header)
    return header + aux


def add_footer(image, partition_size, partition_name, salt):
    if partition_size % 4096:
        raise ValueError("partition size must be 4096-byte aligned")
    if len(image) > partition_size - 4096:
        raise ValueError("image too large for partition")

    vbmeta_offset = align_up(len(image), 4096)
    image = image.ljust(vbmeta_offset, b"\0")

    digest = hashlib.sha256(salt + image).digest()
    desc = make_hash_descriptor(len(image), digest, salt, partition_name)
    vbmeta = make_vbmeta(desc)

    if vbmeta_offset + len(vbmeta) > partition_size - 64:
        raise ValueError("image/AVB does not fit partition")

    out = bytearray(partition_size)
    out[:vbmeta_offset] = image
    out[vbmeta_offset:vbmeta_offset + len(vbmeta)] = vbmeta
    footer = struct.pack(
        ">4sIIQQQ28s",
        FOOTER_MAGIC,
        AVB_VERSION_MAJOR,
        AVB_VERSION_MINOR,
        len(image),
        vbmeta_offset,
        len(vbmeta),
        b"\0" * 28,
    )
    out[-64:] = footer
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--input", required=True)
    ap.add_argument("--output", required=True)
    ap.add_argument("--partition-size", type=lambda s: int(s, 0), required=True)
    ap.add_argument("--partition-name", default="boot")
    ap.add_argument("--salt", default=None,
                    help="hex salt; random by default")
    args = ap.parse_args()

    with open(args.input, "rb") as f:
        image = f.read()
    salt = bytes.fromhex(args.salt) if args.salt else os.urandom(32)
    result = add_footer(image, args.partition_size, args.partition_name, salt)
    with open(args.output, "wb") as f:
        f.write(result)
    print(f"wrote {args.output}: {len(result)} bytes, image {len(image)} bytes, "
          f"salt {salt.hex()}")


if __name__ == "__main__":
    main()
