use crate::{Error, Result};
use zeroize::Zeroizing;

const ALNUM: &[u8] = b"ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnpqrstuvwxyz23456789";
const SPECIAL: &[u8] = b"!@#";

/// Sample a full candidate at once. Rejection avoids modulo bias and keeps
/// the special character's position independent of the other characters.
pub fn generate_password() -> Result<String> {
    let mut random = Zeroizing::new([0_u8; 32]);
    let mut next = random.len();
    let mut choose = |range: usize| -> Result<usize> {
        loop {
            if next == random.len() {
                getrandom::fill(&mut *random).map_err(|_| Error::Random)?;
                next = 0;
            }
            let byte = usize::from(random[next]);
            next += 1;
            if byte < 256 / range * range {
                return Ok(byte % range);
            }
        }
    };

    let mut bytes = Zeroizing::new([0_u8; 16]);
    loop {
        let special = choose(bytes.len())?;
        for (index, byte) in bytes.iter_mut().enumerate() {
            let alphabet = if index == special { SPECIAL } else { ALNUM };
            *byte = alphabet[choose(alphabet.len())?];
        }
        if bytes.iter().any(u8::is_ascii_lowercase)
            && bytes.iter().any(u8::is_ascii_uppercase)
            && bytes.iter().any(u8::is_ascii_digit)
        {
            return Ok(bytes.iter().copied().map(char::from).collect());
        }
    }
}

#[test]
fn generated_passwords_match_the_fixed_policy() -> Result<()> {
    for _ in 0..1024 {
        let password = generate_password()?;
        assert_eq!(password.len(), 16);
        assert!(password.bytes().any(|x| x.is_ascii_lowercase()));
        assert!(password.bytes().any(|x| x.is_ascii_uppercase()));
        assert!(password.bytes().any(|x| x.is_ascii_digit()));
        assert_eq!(password.bytes().filter(|x| SPECIAL.contains(x)).count(), 1);
        assert!(
            password
                .bytes()
                .all(|x| x.is_ascii_alphanumeric() || SPECIAL.contains(&x))
        );
        assert!(!password.bytes().any(|x| b"0Oo1Il".contains(&x)));
    }
    Ok(())
}
