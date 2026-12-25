import glean.speak
open glean

/-! closed-world variable-width 3D Skilling Hilbert map (bits in 1..21) and exact 128-bit
    modular accumulator law for softshell (ss_hilbert3_encode/decode and ss_u128_add/sub). -/

world ss_kernel closed where
  registers
    key[k < 1]  : u64
    lo[k < 1]   : u64
    hi[k < 1]   : u64
    x[k < 4]    : u32
    tmp[k]      : u32 lent
    cry[k]      : u64 lent
  fns
    ss_bit_at(v, b) = (v >> b) & 1
    ss_low_mask(b) = (1 << b) - 1
    ss_tri_bit(v, b, sh) = ((v >> b) & 1) << (b * 3 + sh)
    ss_key_axis(k, b, sh) = ((k >> (b * 3 + sh)) & 1) << b
    ss_ult(a, b) = ((a ^ -9223372036854775807 - 1) < (b ^ -9223372036854775807 - 1)) ? 1 : 0

/-- bijective 3D Skilling Hilbert transform parameterized by bits in 1..21 -/
law ss_hilbert3(bits) of ss_kernel {
  each s < bits - 1 {
    let b = bits - 1 - s
    let mask = ss_low_mask(b)
    borrow tmp[1] {
      tmp[0] ^= ss_bit_at(x[0], b)
      when tmp[0] == 1 { x[0] ^= mask }
      tmp[0] ^= ss_bit_at(x[0], b)
    }
    borrow tmp[1] {
      tmp[0] ^= ss_bit_at(x[1], b)
      when tmp[0] == 1 { x[0] ^= mask }
      when tmp[0] == 0 {
        x[0] ^= x[1] & mask
        x[1] ^= x[0] & mask
        x[0] ^= x[1] & mask
      }
      tmp[0] ^= ss_bit_at(x[1], b)
    }
    borrow tmp[1] {
      tmp[0] ^= ss_bit_at(x[2], b)
      when tmp[0] == 1 { x[0] ^= mask }
      when tmp[0] == 0 {
        x[0] ^= x[2] & mask
        x[2] ^= x[0] & mask
        x[0] ^= x[2] & mask
      }
      tmp[0] ^= ss_bit_at(x[2], b)
    }
  }
  x[1] ^= x[0]
  x[2] ^= x[1]
  borrow tmp[1] {
    each s < bits - 1 {
      let b = bits - 1 - s
      when ss_bit_at(x[2], b) == 1 { tmp[0] ^= ss_low_mask(b) }
    }
    x[0] ^= tmp[0]
    x[1] ^= tmp[0]
    x[2] ^= tmp[0]
    tmp[0] ^= x[2] >> 1
  }
  each b < bits {
    key[0] ^= ss_tri_bit(x[0], b, 2) | ss_tri_bit(x[1], b, 1) | ss_tri_bit(x[2], b, 0)
  }
  each b < bits {
    x[0] ^= ss_key_axis(key[0], b, 2)
    x[1] ^= ss_key_axis(key[0], b, 1)
    x[2] ^= ss_key_axis(key[0], b, 0)
  }
}

/-- exact reversible 128-bit modular addition matching ss_u128_add and ss_u128_sub -/
law ss_add128(blo, bhi) of ss_kernel {
  borrow cry[1] {
    lo[0] += blo
    cry[0] ^= ss_ult(lo[0], blo)
    hi[0] += bhi + cry[0]
    cry[0] ^= ss_ult(lo[0], blo)
  }
}

def main : IO Unit := speak "" ss_kernel [ss_hilbert3.c, ss_add128.c]
