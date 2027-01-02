// Where tests/test_paths.c has another answer than x509-limbo. A name that ends with ':' stands for all below it.
#define FORM "the suite asks for the form an authority must keep to; RFC 5280, 6.1 does not ask whoever checks a path"
#define FORUM "a rule of the CA/Browser Forum for authorities, not of RFC 5280"
#define SIGNS "TLS 1.3 needs a key that may sign (RFC 8446, 4.4.2.2)"
#define NEW "ML-DSA is not supported"
{"rfc5280::aki::", FORM}, {"rfc5280::ski::", FORM},
{"rfc5280::nc::permitted-dns-match-noncritical", FORM " (what it says is kept to)"},
{"rfc5280::nc::invalid-dnsname-leading-period", "\".x\" for all names below x is how many authorities write it"},
{"rfc5280::nc::not-allowed-in-ee-noncritical", FORM}, {"rfc5280::nc::not-allowed-in-ee-critical", FORM},
{"rfc5280::nc::nc-permits-invalid-dns-san", "the odd name can never be the one that is asked for"},
{"rfc5280::nc::permitted-dn-match", "the certificate has no name to ask for"},
{"rfc5280::pc::ica-noncritical-pc", FORM},
{"rfc5280::san::noncritical-with-empty-subject", FORM}, {"rfc5280::san::underscore-dns", "such names exist"},
{"rfc5280::serial::zero", FORM}, {"rfc5280::root-non-critical-basic-constraints", FORM}, {"rfc5280::leaf-ku-keycertsign", FORM},
{"rfc5280::ca-as-leaf", SIGNS}, {"pathlen::validation-ignores-pathlen-in-leaf", SIGNS},
{"rfc9881::", NEW},
{"webpki::aki::", FORUM}, {"webpki::cn::", "the common name is never looked at (RFC 9525, 2)"}, {"webpki::eku::", FORUM},
{"webpki::san::public-suffix-multi-label-wildcard-san", "there is no list of public suffixes here"},
{"webpki::san::san-critical-with-nonempty-subject", FORUM}, {"webpki::malformed-aia", FORUM},
{"webpki::forbidden-rsa-not-divisible-by-8-in-root", FORUM}, {"webpki::forbidden-rsa-key-not-divisible-by-8-in-leaf", FORUM},
{"webpki::ee-basicconstraints-ca", FORUM},
