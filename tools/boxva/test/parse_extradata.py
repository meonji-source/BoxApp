#!/usr/bin/env python3
"""Parse the AnnexB SPS+PPS blob dump_extradata.c saved, from the spec."""
import sys


class Bits:
    def __init__(self, data):
        self.data = data
        self.pos = 0

    def u(self, n):
        v = 0
        for _ in range(n):
            byte = self.data[self.pos >> 3]
            v = (v << 1) | ((byte >> (7 - (self.pos & 7))) & 1)
            self.pos += 1
        return v

    def ue(self):
        zeros = 0
        while self.u(1) == 0:
            zeros += 1
        return (1 << zeros) - 1 + (self.u(zeros) if zeros else 0)

    def se(self):
        v = self.ue()
        return (v + 1) // 2 if v & 1 else -(v // 2)


def nals(data):
    out, i = [], 0
    while True:
        j = data.find(b"\x00\x00\x01", i)
        if j < 0:
            break
        start = j + 3
        k = data.find(b"\x00\x00\x01", start)
        body = data[start:] if k < 0 else data[start:k]
        out.append(body)
        if k < 0:
            break
        i = k
    return out


def unescape(nal):
    out, i = bytearray(), 0
    while i < len(nal):
        if nal[i:i + 3] == b"\x00\x00\x03":
            out += b"\x00\x00"
            i += 3
        else:
            out.append(nal[i])
            i += 1
    return bytes(out)


def parse_sps2(rbsp):
    b = Bits(rbsp)
    profile = b.u(8)
    constraints = b.u(8)
    level = b.u(8)
    sps_id = b.ue()
    chroma, depth_l, depth_c = 1, 0, 0
    if profile in (100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135):
        chroma = b.ue()
        if chroma == 3:
            b.u(1)
        depth_l = b.ue()
        depth_c = b.ue()
        b.u(1)
        assert b.u(1) == 0, "scaling matrices present"
    log2_frame_num = b.ue()
    poc_type = b.ue()
    log2_poc = None
    delta_always = None
    if poc_type == 0:
        log2_poc = b.ue()
    elif poc_type == 1:
        delta_always = b.u(1)
        b.se()
        b.se()
        for _ in range(b.ue()):
            b.se()
    num_ref = b.ue()
    gaps = b.u(1)
    width = (b.ue() + 1) * 16
    height = (b.ue() + 1) * 16
    frame_mbs_only = b.u(1)
    if not frame_mbs_only:
        b.u(1)                   # mb_adaptive_frame_field_flag
        height *= 1              # one field
    direct8x8 = b.u(1)
    crop = b.u(1)
    if crop:
        left = b.ue(); right = b.ue(); top = b.ue(); bottom = b.ue()
    else:
        left = right = top = bottom = 0
    vui = b.u(1)
    stop = b.u(1)
    return dict(profile=profile, constraints=constraints, level=level,
                sps_id=sps_id, chroma=chroma, bit_depth_luma=depth_l,
                bit_depth_chroma=depth_c, log2_max_frame_num_minus4=log2_frame_num,
                poc_type=poc_type, log2_max_poc_lsb_minus4=log2_poc,
                delta_pic_order_always_zero=delta_always, num_ref_frames=num_ref,
                gaps=gaps, width=width, height=height,
                frame_mbs_only=frame_mbs_only, direct_8x8=direct8x8,
                crop=(left, right, top, bottom), vui=vui, stop_bit=stop)


def parse_pps(rbsp):
    b = Bits(rbsp)
    d = dict(pps_id=b.ue(), sps_id=b.ue(), entropy=b.u(1),
             pic_order_present=b.u(1), num_slice_groups_minus1=b.ue(),
             weighted_pred=b.u(1), weighted_bipred=b.u(2),
             pic_init_qp_minus26=b.se(), pic_init_qs_minus26=b.se(),
             chroma_qp_index_offset=b.se(),
             deblocking=b.u(1), constrained_intra=b.u(1),
             redundant_pic_cnt=b.u(1))
    if b.pos < len(rbsp) * 8:
        # more_rbsp_data(): a one bit followed by zero padding means no more data
        saved = b.pos
        rest = []
        while b.pos < len(rbsp) * 8:
            rest.append(b.u(1))
        more = not (rest[0] == 1 and all(x == 0 for x in rest[1:]))
        b.pos = saved
        d["extension"] = more
        if more:
            d["transform_8x8"] = b.u(1)
            d["pic_scaling_matrix"] = b.u(1)
            assert d["pic_scaling_matrix"] == 0
            d["second_chroma_qp_index_offset"] = b.se()
    return d


data = open(sys.argv[1], "rb").read()
blobs = nals(data)
assert len(blobs) == 2, blobs
sps = parse_sps2(unescape(blobs[0][1:]))
pps = parse_pps(unescape(blobs[1][1:]))
print("SPS", sps)
print("PPS", pps)
