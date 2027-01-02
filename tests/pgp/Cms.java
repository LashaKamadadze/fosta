// S/MIME as Bouncy Castle does it, for tests/pgp/interop-smime.sh: a stranger to OpenSSL, and the only one at hand that has AuthEnvelopedData
// with attributes, and X25519.   java -cp ... Cms COMMAND ...
//   sign P12 HASH CONTENT OUT | verify SIG CONTENT ROOT | encrypt CERT CIPHER WAY CONTENT OUT | decrypt P12 IN OUT
// CIPHER: AES128_CBC ... AES256_GCM; WAY: plain, oaep, attributes, or the number of an agreement (1.3.132.1.11.1)
import java.io.*;
import java.nio.file.*;
import java.security.*;
import java.security.cert.*;
import java.util.*;
import org.bouncycastle.asn1.*;
import org.bouncycastle.asn1.cms.*;
import org.bouncycastle.asn1.pkcs.PKCSObjectIdentifiers;
import org.bouncycastle.asn1.x509.AlgorithmIdentifier;
import org.bouncycastle.cert.X509CertificateHolder;
import org.bouncycastle.cert.jcajce.*;
import org.bouncycastle.cms.*;
import org.bouncycastle.cms.jcajce.*;
import org.bouncycastle.operator.*;
import org.bouncycastle.operator.jcajce.*;
import org.bouncycastle.util.Store;

public class Cms {
    static final String BC = "BC";
    static byte[] read(String path) throws Exception { return Files.readAllBytes(Path.of(path)); }
    static X509Certificate cert(String path) throws Exception {
        try (InputStream in = new FileInputStream(path)) { return (X509Certificate) CertificateFactory.getInstance("X.509", BC).generateCertificate(in); }
    }
    static KeyStore keys(String path) throws Exception {
        KeyStore s = KeyStore.getInstance("PKCS12", BC);
        try (InputStream in = new FileInputStream(path)) { s.load(in, "pw".toCharArray()); }
        return s;
    }
    static String owner(KeyStore s) throws Exception {
        for (String a : Collections.list(s.aliases())) if (s.isKeyEntry(a)) return a;
        throw new Exception("no key");
    }
    static void sign(String p12, String hash, String content, String out) throws Exception {
        KeyStore s = keys(p12);
        String a = owner(s);
        PrivateKey k = (PrivateKey) s.getKey(a, "pw".toCharArray());
        String alg = switch (k.getAlgorithm()) { case "RSA" -> hash.equals("PSS") ? "SHA256withRSAandMGF1" : hash + "withRSA"; case "Ed25519", "EdDSA" -> "Ed25519"; default -> hash + "withECDSA"; };
        CMSSignedDataGenerator g = new CMSSignedDataGenerator();
        g.addSignerInfoGenerator(new JcaSignerInfoGeneratorBuilder(new JcaDigestCalculatorProviderBuilder().setProvider(BC).build())
                .build(new JcaContentSignerBuilder(alg).setProvider(BC).build(k), (X509Certificate) s.getCertificate(a)));
        g.addCertificates(new JcaCertStore(Arrays.asList(s.getCertificateChain(a))));
        Files.write(Path.of(out), g.generate(new CMSProcessableByteArray(read(content)), false).getEncoded());
    }
    static void verify(String sig, String content, String root) throws Exception {
        CMSSignedData d = new CMSSignedData(new CMSProcessableByteArray(read(content)), read(sig));
        Store<X509CertificateHolder> certs = d.getCertificates();
        List<X509Certificate> all = new ArrayList<>();
        for (X509CertificateHolder h : certs.getMatches(null)) all.add(new JcaX509CertificateConverter().setProvider(BC).getCertificate(h));
        if (d.getSignerInfos().size() == 0) throw new Exception("nobody signed");
        for (SignerInformation i : d.getSignerInfos().getSigners()) {
            X509CertificateHolder h = (X509CertificateHolder) certs.getMatches(i.getSID()).iterator().next();
            if (!i.verify(new JcaSimpleSignerInfoVerifierBuilder().setProvider(BC).build(h))) throw new Exception("the signature is wrong");
            X509CertSelector who = new X509CertSelector();
            who.setCertificate(new JcaX509CertificateConverter().setProvider(BC).getCertificate(h));
            PKIXBuilderParameters p = new PKIXBuilderParameters(Set.of(new TrustAnchor(cert(root), null)), who);
            p.setRevocationEnabled(false);
            p.addCertStore(CertStore.getInstance("Collection", new CollectionCertStoreParameters(all), BC));
            CertPathBuilder.getInstance("PKIX", BC).build(p);
        }
        System.out.println("good");
    }
    static RecipientInfoGenerator to(X509Certificate c, String way) throws Exception {
        if (c.getPublicKey().getAlgorithm().equals("RSA")) {
            if (!way.equals("oaep")) return new JceKeyTransRecipientInfoGenerator(c).setProvider(BC);
            return new JceKeyTransRecipientInfoGenerator(c, new JcaAlgorithmParametersConverter().getAlgorithmIdentifier(PKCSObjectIdentifiers.id_RSAES_OAEP,
                    new javax.crypto.spec.OAEPParameterSpec("SHA-256", "MGF1", java.security.spec.MGF1ParameterSpec.SHA256, javax.crypto.spec.PSource.PSpecified.DEFAULT))).setProvider(BC);
        }
        KeyPairGenerator g = KeyPairGenerator.getInstance(c.getPublicKey().getAlgorithm(), BC); // a key for this letter alone
        if (c.getPublicKey() instanceof java.security.interfaces.ECPublicKey e) g.initialize(e.getParams());
        KeyPair own = g.generateKeyPair();
        JceKeyAgreeRecipientInfoGenerator r = new JceKeyAgreeRecipientInfoGenerator(new ASN1ObjectIdentifier(way), own.getPrivate(), own.getPublic(), CMSAlgorithm.AES256_WRAP);
        r.addRecipient(c);
        return r.setProvider(BC);
    }
    static void encrypt(String cert, String cipher, String way, String content, String out) throws Exception {
        ASN1ObjectIdentifier alg = (ASN1ObjectIdentifier) CMSAlgorithm.class.getField(cipher).get(null);
        CMSTypedData in = new CMSProcessableByteArray(read(content));
        OutputEncryptor e = new JceCMSContentEncryptorBuilder(alg).setProvider(BC).build();
        if (!cipher.endsWith("GCM")) {
            CMSEnvelopedDataGenerator g = new CMSEnvelopedDataGenerator();
            g.addRecipientInfoGenerator(to(cert(cert), way));
            Files.write(Path.of(out), g.generate(in, e).getEncoded());
            return;
        }
        CMSAuthEnvelopedDataGenerator g = new CMSAuthEnvelopedDataGenerator();
        g.addRecipientInfoGenerator(to(cert(cert), way));
        if (way.equals("attributes")) { // what the code covers beside the content
            ASN1EncodableVector v = new ASN1EncodableVector();
            v.add(new org.bouncycastle.asn1.cms.Attribute(CMSAttributes.contentType, new DERSet(CMSObjectIdentifiers.data)));
            v.add(new org.bouncycastle.asn1.cms.Attribute(CMSAttributes.signingTime, new DERSet(new Time(new Date()))));
            g.setAuthenticatedAttributeGenerator(new SimpleAttributeTableGenerator(new AttributeTable(v)));
        }
        Files.write(Path.of(out), g.generate(in, (OutputAEADEncryptor) e).getEncoded());
    }
    static void decrypt(String p12, String path, String out) throws Exception {
        KeyStore s = keys(p12);
        PrivateKey k = (PrivateKey) s.getKey(owner(s), "pw".toCharArray());
        byte[] b = read(path);
        ASN1ObjectIdentifier type = ContentInfo.getInstance(b).getContentType();
        RecipientInformationStore all = type.equals(CMSObjectIdentifiers.authEnvelopedData) ? new CMSAuthEnvelopedData(b).getRecipientInfos() : new CMSEnvelopedData(b).getRecipientInfos();
        for (RecipientInformation r : all) {
            Recipient how = r instanceof KeyAgreeRecipientInformation ? new JceKeyAgreeEnvelopedRecipient(k).setProvider(BC) : new JceKeyTransEnvelopedRecipient(k).setProvider(BC);
            Files.write(Path.of(out), r.getContent(how));
            System.out.println(type.equals(CMSObjectIdentifiers.authEnvelopedData) ? "AuthEnvelopedData" : "EnvelopedData");
            return;
        }
        throw new Exception("for nobody");
    }
    public static void main(String[] a) throws Exception {
        Security.addProvider(new org.bouncycastle.jce.provider.BouncyCastleProvider());
        switch (a[0]) {
            case "sign" -> sign(a[1], a[2], a[3], a[4]);
            case "verify" -> verify(a[1], a[2], a[3]);
            case "encrypt" -> encrypt(a[1], a[2], a[3], a[4], a[5]);
            case "decrypt" -> decrypt(a[1], a[2], a[3]);
            default -> throw new Exception("what?");
        }
    }
}
