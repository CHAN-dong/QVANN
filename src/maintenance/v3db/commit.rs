// Same Poseidon and input order as V3DB/src/merkle_ver.
// Parallelize independent lists. Always visit padded slots too.
use plonky2::{
    field::{
        goldilocks_field::GoldilocksField as F,
        types::{Field, PrimeField64},
    },
    hash::poseidon::PoseidonHash,
    plonk::config::Hasher,
};
use rayon::prelude::*;
fn h(x: &[F]) -> F {
    PoseidonHash::hash_no_pad(x).elements[0]
}
#[no_mangle]
pub unsafe extern "C" fn lists(
    offset: usize,
    l: usize,
    n: usize,
    m: usize,
    items: *const i32,
    codes: *const u16,
    out: *mut u64,
) {
    let ids = std::slice::from_raw_parts(items, l * n);
    let pq = std::slice::from_raw_parts(codes, l * n * m);
    let roots = std::slice::from_raw_parts_mut(out, l);
    roots.par_iter_mut().enumerate().for_each(|(i, r)| {
        let mut row = vec![F::ZERO; 4 + m];
        let mut leaves = vec![F::ZERO; n];
        row[0] = F::from_canonical_usize(offset + i);
        for j in 0..n {
            let p = i * n + j;
            row[1] = F::from_canonical_usize(j);
            row[2] = F::from_bool(ids[p] >= 0);
            row[3] = F::from_canonical_u32(ids[p].max(0) as u32);
            for (v, &x) in row[4..].iter_mut().zip(&pq[p * m..p * m + m]) {
                *v = F::from_canonical_u16(x);
            }
            leaves[j] = h(&row);
        }
        let mut len = n;
        while len > 1 {
            len /= 2;
            for j in 0..len {
                leaves[j] = h(&leaves[2 * j..2 * j + 2]);
            }
        }
        *r = leaves[0].to_canonical_u64();
    });
}

// Dimensions are checked in maintenance_v3db.py before crossing the FFI.
// Each IVF leaf commits to its ordinal, center and padded list root.
#[no_mangle]
pub unsafe extern "C" fn snapshot(
    l: usize,
    d: usize,
    k: usize,
    centers: *const i32,
    books: *const i32,
    roots: *const u64,
    out: *mut u64,
) {
    let c = std::slice::from_raw_parts(centers, l * d);
    let r = std::slice::from_raw_parts(roots, l);
    let mut leaves = Vec::with_capacity(l);
    for (i, center) in c.chunks_exact(d).enumerate() {
        let mut row = Vec::with_capacity(d + 2);
        row.push(F::from_canonical_usize(i));
        row.extend(center.iter().map(|&v| F::from_noncanonical_i64(v as i64)));
        row.push(F::from_canonical_u64(r[i]));
        leaves.push(h(&row));
    }
    while leaves.len() > 1 {
        leaves = leaves.chunks_exact(2).map(h).collect();
    }
    let b = std::slice::from_raw_parts(books, d * k);
    let flat: Vec<_> = b
        .iter()
        .map(|&v| F::from_noncanonical_i64(v as i64))
        .collect();
    let result = std::slice::from_raw_parts_mut(out, 2);
    result[0] = leaves[0].to_canonical_u64();
    result[1] = h(&flat).to_canonical_u64();
}
