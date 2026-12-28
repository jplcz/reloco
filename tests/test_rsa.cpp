// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// rsa.hpp, and x509_verify.hpp with RSA and P-384, with the crypto library that RELOCO_CRYPTO_* names, if any, and
// reloco's own code beside it.

#include <gtest/gtest.h>

#include <reloco/detail/crypto/rsa_soft.hpp>
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)

#include <reloco/array.hpp>
#include <reloco/base64.hpp>
#include <reloco/digest.hpp>
#include <reloco/rsa.hpp>
#include <reloco/vector.hpp>
#include <reloco/x509_verify.hpp>

#include <cstddef>

namespace {

using reloco::error;
using reloco::rsa_padding;
using reloco::rsa_public_key;
using reloco::rsa_verifier;
using reloco::span;
using reloco::string_view;
using reloco::x509_certificate;
using blob = reloco::vector<std::byte>;

// Made with OpenSSL: keys, signatures of "RSA in reloco" with SHA-256 (2048 bits), SHA-384 (3072) and SHA-512 (4096),
// and certificates. The keys of odd sizes and their signatures (SHA-256) are made with Python.
constexpr string_view key_2048 =
    "MIIBCgKCAQEA3hpy7Oi0xSqIWGFLv0CoRPLgAJzSEAZWNRMykc8gX9hZihXzGfyC5C20S1pEhJl9eqlEs+i0/TepXeULOHGXH2xY5Xh0ik9lw/"
    "+u9ESbP1TWv12UDrNHlAOktyfYfUrZ2oQgJpHEtX+fd5c3k8DE6IK6/fbIF0L1tskxBphGAjIop5xaY0eEW9Bg1nNwEakZcEp04qsI/7Lteqdm"
    "kfK2aT+HOm7/cnBuOd5i+sFgFpPuqAL59tcRpeOKhOgKnBxh4mM8nlFJvD3uiKP6zkfdm/CjrfPPy2veGfbN1WhzzjDP0o/60vwFIXbsfJRJG3"
    "fE1sH6Oo3QQHN8xr3tJ0eU0wIDAQAB";
constexpr string_view key_3072 =
    "MIIBigKCAYEAqvxUHBc1tH0V5Ws/Q/IrAtm59CW+EtYTU3PWJTGc2hDpVtbq9g/hpru2D0xk4PDB3s0VkeVk9bf86+B1fNo2w1eWAtEKjTCj3+"
    "Vd/YxlVJ/vKlHkiL7dI1+rIIkAOoa6NZQoK1DLvTEj5kAu+B1KwpOkurnTr3oRkoCAyvEZ4PbtEj/W60Mroy6UbgFgVr2EP3D/d3rVj05yJP3Q"
    "T0moN1nx3nRuLLTyY7lj0RRgjnf+71M0FoC6yiaFZ9KjJzKH36h6BPXS+8zlxoJ8XRR70KSZYoCrh8wTzXksCbv9u8yGTL7A/3eEMI/H3b5Jhl"
    "yWJAgpMmMcNtE+uVi6SsqWDa97fbgYxRVhFjAwu7Mk4WUcjRb3E4EZpxzhmQL6BLbLCBXuWvB0Uq7h87ej5WPbMfbQZLv0s3/umbJRgFcJzXE5"
    "LmodBvbHvHwt/+psGk6JvwW1JGhtib0OgcGVSYmJcyYFe4UcJu0gLjfy8zwRl49xBC79amAyODMmoOKwIjV5AgMBAAE=";
constexpr string_view key_4096 =
    "MIICCgKCAgEAtXFX/XicQuS4jriDcw297cO+UjJBBahpQWb+XRESEcXo/zzmrDIMiEKDvqgm6SYAbo0X/WJ6nxRAvQStLjwVQPg53PCgwRVXUS"
    "LznmRppx5uYDSNfBaur5Z2lvIs3Ev/PYKpEr8S23vz9GgFykdPXzwPyVmOEtj/lhtXoVe69cSZZfOwVZiqorqcDPLAqZrCfQv6HcdKAVj1h5tW"
    "1WCqp/AdV0sPmPhGaKpGZc8Bp8+JKfwNrUUr6gFbOPYfNrkmUP3thrrIbqHpVG0VndREnY3iYiba1LVU8OHD70D5He657Wh/eRSwDqs2ayORhU"
    "s/kecwPA/ixGc8T47nBn3o/127GQbrUdBvCVt73JIRQ+E9PL/DJ8boI5QstvhJSEt9DKUHzRmYH56D4VadZDzrtMK0dthf+sesDm7WXDXkrN5l"
    "qTOTCi03oxLKkO6/Z+kpoBzlapeijfoDZg6I3PoiblOfboW8UI5zJVdHmLZTbH126AC1iqf9yf2vdKtrKHgN3t9GyAsgXVkQAg+Os+WSLBHoW0"
    "ubhwUoLRplPJ5zFfTxmqkZ0ITBww8EbjB26/e/yp1APcPMlAwBTOA3Y2XrT2DD7Dt8MDnU1yHpPUXFApI0X4i9LDxnC1uM9G2OPBN6K1NS0M28"
    "8pmwi5wg9zK8UCswKWSSX89WO5ngg/sH4F8CAwEAAQ==";
constexpr string_view key_2049 =
    "MIIBCgKCAQEBU58I6SjVXggi/yknLk6j2Fd9P+xN1dMFKMkAvSJcCCwW3wV4b5IAiBRLf8rJ18Z9NJoSTGgapD08nmj7tOdWDxtlCFC4hVCdP8"
    "DxCI0MAOUxTlrL/Uy0abidSfOO2uwUzPLdEnvHNuW9o6E2lilG9LdhKxs8kOCe/Xr7875iL2khgFBmTkDrEu4xO5DU9nbnMLsyg+6cJAAcDGy8"
    "ii8EM4pnedgFLaXPtqJgBbe9XeLpWdvFxl1thErVW3XQnl+iF928/myuiJf9cpLiaGAZg8si1WUjtxi0eM5BqMec8YjidogYBSIP4eeGA3X9vd"
    "CxPhmb2j88PZxf9SphL2ta3QIDAQAB";
constexpr string_view key_2053 =
    "MIIBCgKCAQEcyMEa18qk/afAzB+Y+UX53GCwyQySNN0/S/pK0ZyyyW4f6ksCh7i0FvdcvUoH6t9OScKlsyfq/nQhSS9rarMiOjvGXktIEzP+6d"
    "1dUqGUAfluewpgRFpE5tpvq+9Vc6fs17qBkPZ282NrOjaXJ+4yN2iTgycLJWZpaRz44vQ5i0xwCuzKU+KlJ9d6DXloRP2f/h/8bkGBfvvJSs3z"
    "fXsKFocW4+Fgi/k9jDJ1J24IPutPG8eEXzqx87gaSwtfCp9iRoOQF1FJnuDqPFAj3V2FZadE/GHu+WXcYp8abuoOvAfg9FXRTV6I58KgbrvDMv"
    "64SQ6CTZMv9oF5c1gP5cOG0QIDAQAB";
constexpr string_view pkcs1_2048 =
    "mt0KH+1vROVbYDBdUMOkTvR7VM3njUcxduV/Gb+nVxZJ36HDUheo25XUCSXU0SQ20vsHNak4Vfoo/MOQqkKJUYyA81wQT6tD9PfVFeEtSzpYIA"
    "1lIb52nYYR5nEo1R3wfhVsJaVWtomEtXxdleqYvJhW2jMYveVQUXUZRvSEsQMIzSaUXgjpExKa/osNQojPo6JCqO8+xS1yx51v75mjmfxJ8UWA"
    "JMYGD2A8m783UVB8v8+vAiiUVqaERD5ENpCn6tztg5OEOKHx74D+h8cfPuVOr8K2yikbLaP6HOFMT85G4rbRCP3cZ49OegyOwXEZD1BIDniJ5G"
    "avmUdQwkm61A==";
constexpr string_view pss_2048 =
    "IwT0q9TtkC9r7U4gWFiWRdQUMsstUj+1KcR3MGNxnFOjkSGU/R7brHaEWl11wa9Hy6Ju+sgP1qm/OnD7VJ64KTh6SfVTci1R9iyN+cITgnMZgB"
    "886QvG9JKlPtVRng/6no1KJaLOJDvwlUDMWR3ppkNhuff8YlZOPLWbvQcfyIIvTMGr13pWX6ML8bY2h0EilSR6DHZrrUADaXZgRmeRqwPnbSeS"
    "rz9RSBvxkJRMyFRChWFRl2s7Dv3xd0l/AIspbjpVeIQYIQ2tyrgzcsj8AjC/9W4RPLMn5Hi9L5JuipsUSuzjrSP656mIJM4vME2u9H32IGGqSd"
    "93E2KoUP4hVw==";
constexpr string_view pss_2048_short_salt =
    "Gv1Y8MKWjMEOdPb1vPpHxEa3AbzoDRhX5qctH0iX01KoP8BoxdVHC/epyUwwVFc+FAp12B1NvuLuTBPDD5Or0rTFADn86R4do4J2UmmKsp6qup"
    "7mHBzKfL3SSX5F/au79NAUSGv3PQj7K431mgRbIl0GcKutFIZXo9yYYAo668DIJZwTybErIc3hBXjY1+Si5onFn/M9IG61HLCiT/pdpzIJ2X+F"
    "rNrCjvQWcrmSUaHp9DwfyCNgqFTzXwA3RDqVTKZRAsvIaLln72MY6wheDn6Ku4FgiSdgVy8BNNzdCEmwq6Yn+L5eES4ON+6sOgkVxvkYI0fOvU"
    "gesU09BcgvxA==";
constexpr string_view pkcs1_3072 =
    "lNb2OApitdWALdfl1deq1+qxsiaRkCqZqoK43am3BDDeakxH7NPgx770Wv+skjYgphemSHavZIFts/NtZEfmI/bpv4LO8MMP9LcUUz3MPmDm2G"
    "AvnfZ+qYjPfAyfdZ6eNzQ44cIrCSJKdluCFH8HyhrRvjintkcs/Z0PX0Jrb9yX4uTO2jWat4UfvHRQHCA4fsX349IJdEwMCt99L971tMW5j4w0"
    "HhsKZ3AJ3yd11tN078TgzUn5iGp1VYtAO6CAHAnvfbxhPTlOPgr5FaU+dbRGS7zGJTjYTcn9G72kUkWgPp48j5+BRpbt0tB2P/zbHLElvWKa6A"
    "Plo68F8IxSLkVS7UtFn9FPinhQ0Asjczw+x9DDmm4Fc0j9IorXRiPwomAenXOmpJCNAQ+eYOhAwAYPHfOB2ZiZBmDldlrGphi6Yh/RFgZtIUcG"
    "dsdF46KrhqEJrlIA/VLu7vDEE8Zd2Gb2Euq2vwo+h5FjggPZ2x7nnfAM6/D1XjMzPVvu05vp";
constexpr string_view pss_3072 =
    "oVRjPqgCIJdDg6eKWC4VFVgwhtOZVD4yLiXCH83I4nwENHH27WVICuz2YTo4dSLh/dan+jDXsLIGF2EttH31q5ldzOvISuaCq88yHbHvtNrXUb"
    "IV3P7aCGX/xMicWcZqBiEt8vgoln6l9gPIzysM8X45239CAUoGT/eBYF5XO2Q55Aaq1n46+I7dwILyPxdlN4XH0PbIiM3bsLBRNqmYDRk7lWmZ"
    "ES63CUh9E5sHngrbkfqDoI7xvbMBiry6XRWxz70iicFICUVCEppSEpT8gzDutkOG2TiQ7WiLeOnXnpPkbdAttKnc41fJx9csoFXJgCIc/zbzN9"
    "LWXp2EpNOFdc2YqsN5tUkS5eD9sRcB2UuVG8jrZIifbJBHIhP5Tc9UrNHOhiJUzNEzCaQSBvAMA9Stsl3wZfR/Rsk6TCtwXp76tNUmVrIxbv+n"
    "yLMFQlodS97lYLteZCWBOYdwIepElD0U6ZwvpwqRhtmUE4BAzbL7WwNpITmyiIaVql+2ivu2";
constexpr string_view pkcs1_4096 =
    "hZ/9h74FzJK3TDOSISZ8sxk9B1ze28GOJUk5PZu47Zak1ErhIHucSjqUhXaa1cyx7vAOB1MBXYVZv7zxWvqQsU6wboPVKegleHFPk+T23Z5H5c"
    "cJxncuvnEy3aW3PJzFDL9rrI7GrY7C0u2ADFEHjIG5MXhouMrUUNeGW18rIxT3nApDcjhk3CtqJYv3sOsGSDGXkV+RaXqnxAoTOPjK+7W/L1Cn"
    "SuAnHTeBJPPDxQqZUzPy0b7c5nthc8R5th4FbYAPN/lN+1mHlM9e+pgC5aNUjMxfCNZvl5YBN7PIlJ37QzkkgxN4qfSTcVMzNasKdCPgS6DgL6"
    "9CgGYpdFdhhRYoHEi8Q04OJM8rCpzBZHwapvviLeIvUYyvCajYc1NWVDrLEC9VH1JdeZCY0hs5Hj4tAzCUeYMEYPgdg6FUhmViMGl1X8q7ybU1"
    "l2O5QhgQ06y0oZL/YIOifpSIfESNHWuarYJwaOmvrusjrtBBoRh9wIY7PzML5Kni1cmW7NDD885ERU3dE5iN7bXUA6WX0alvBEBKMNlq4hDBqA"
    "15PPxnHJ5R4ueLDk4Fbiwc/xmcId0uEXdPtdk5VoKELYhmocu4KoZkol5HKTuHZ5/4jNTwMw6aVZTx316oit9id59Xx9FAy7y8oDPkSgo/+E8F"
    "JVI+nMpGvw5W0TOAr1VzEAQ=";
constexpr string_view pss_4096 =
    "JaheOkTUvu4T6zH7OPmvGIImNw+v24ZKbrdwo/Bp0GM5Ry4I6E7diPKCBVQSk/hNVVpR2hStUCSKnJ2qTpY/FW9Y1j3V04o8OIwRQ5pZMOntn1"
    "0+6WVBe16pawMhQPshjVkJdhm8GSV9Y4VIIMCFdZ9a2ixjrL5Fjusr7BA50kkEOMrHUmjZYC85KIQGnSTLjB0Gx0oXkJ1dZXVWZSQNvUP1rR8S"
    "Mz3lF1nwIpVFcEztq6CRYeyKv/8DyzO+2q5gXOOZeUC4nD9jJd8uU0JU4L4Fu9P/WtTot1XysporUzHo0JQHJDdHCoLD5eDFQUZq7/nGqZNOL9"
    "BMwLB32FTLzyvTafQu5FXPjp/bwLBWr5yCdiQXfknd+OynKGKUOj0ECCJg6Of/WWCO0F85u1fNr3yP1p/OqPFoNXwGlCr3jsCiKp1oy42T4fCb"
    "nXGoFWVgsNumIdXMehd8lZv5M5WWoNoJWDtp3febGuAiPd46j68tpws3mOzy2s4KL13pIFACnC6ycYwFd7nmJ4oRdVWlgEeMFk5csH4KL8kEH8"
    "W/30pe51sE4opjalXlmK3Ec84RwhSRwZBQllCsGfSDbJmzEy2yoF9pI+OHqh0w3ww+pDG3ijT2blj+Z0lKP4Zjx7p2gxBOwQDJndB6HG+Fflbp"
    "nQ/5q10CqATfaI7TpD2yAUI=";
constexpr string_view pss_2049 =
    "AIV+oTYSkMT1EkpvmaGn3D9DiVJ3GjpLODR55GPApPVsD7JmveWU8EwYdOIl4xZ6tuNOKgbqzSD0dM5RjJKVnRUhaG6v3XKQq5Qj9+tEkumi1w"
    "G5YE4/6qAwvkR+1UY0RvzlnAf4MOaYjnSN79J+U8QmBvBAFm8y2F5zg5nqxlFrzPOeXgcB+Kzf2J6HmDs7tF6ZfrNVAUIHAxXcp0vHUpEY40uj"
    "WEENTOfUv8HxTtfUfvOqoGsM4TWa2QMVmV/yHHUTNRtudqsl+rElrGgXKIsw059xyGnJNz/C5IQ0l7tFylxmWsKCFNwP7EW/I0JUQll1LF7I3T"
    "2u0MVbeqc3lYk=";
constexpr string_view pss_2053 =
    "BAt32IhGXTsQPUmS7hMRZpWg92aHVACZzJm9AUAFBDxyvIEh6ySYB2+YcGtCUYAjrnafnLJ/WUR34DDcV02JTGDSt38PV8h+vTFlnetFRN9/eU"
    "a+fhs2uKEkXXlFrnGZbmMCeDpftor0EM3tygP5+kBLrMmITok4c8RP7XxJ6XJ5M2wgz17KW6nFkq6tJM7DRK7R2lJqRBXBi+DncX4HphlB4loC"
    "kIv3BQkJZWaRhUKKOZGnp4089bJ4eUNjY7kNtqqevV0t9497gYfYaRqSEqPmqJdE4HGu/mzzp2afkxvuN9uEfBTYdhzsD8EjzhpFDe7hsoJA01"
    "6VJskHxBB3fwM=";
constexpr string_view cert_p384 =
    "MIIBojCCASegAwIBAgIUaRj5Yuip1NV08r9ket6iZh6XzU8wCgYIKoZIzj0EAwMwDzENMAsGA1UEAwwEcDM4NDAgFw0yNjEyMjgwNzI3MjdaGA"
    "8yMTI2MTIwNDA3MjcyN1owDzENMAsGA1UEAwwEcDM4NDB2MBAGByqGSM49AgEGBSuBBAAiA2IABPx9dklGM/w+kQvDZ3tx3nXo5+N5C6Rr/FJ2"
    "A3CgBCklL6ymTdpUVLh+FjyL1u0bW1tf2A2G34sH5y5Q3KAyNcNP6lGkdWI4kizpTsq005CEQ06GC23oYcPwCv5eIgV91qNCMEAwHQYDVR0OBB"
    "YEFKnKV+zrIIshbzw3C2hAvGVbAhKVMA8GA1UdEwEB/wQFMAMBAf8wDgYDVR0PAQH/BAQDAgIEMAoGCCqGSM49BAMDA2kAMGYCMQCKIp9yZJJb"
    "AmEOIGKjWPLpHWP3Xvgs5gkYGxGQnQMLM6Ij4FI4+fa4r1xXTCbxXzUCMQDijjHyn+NruGAS5deyW8UNImoOMnDeiKmut2StDzmrvVlItWnZb+"
    "Yukz71k6XNlQQ=";
constexpr string_view cert_rsa =
    "MIIC7jCCAdagAwIBAgIUQ7D3h0EfbKapLs9YqJYNNSJyD88wDQYJKoZIhvcNAQELBQAwDjEMMAoGA1UEAwwDcnNhMCAXDTI2MTIyODA3MjcyN1"
    "oYDzIxMjYxMjA0MDcyNzI3WjAOMQwwCgYDVQQDDANyc2EwggEiMA0GCSqGSIb3DQEBAQUAA4IBDwAwggEKAoIBAQDeGnLs6LTFKohYYUu/QKhE"
    "8uAAnNIQBlY1EzKRzyBf2FmKFfMZ/ILkLbRLWkSEmX16qUSz6LT9N6ld5Qs4cZcfbFjleHSKT2XD/670RJs/VNa/XZQOs0eUA6S3J9h9StnahC"
    "AmkcS1f593lzeTwMTogrr99sgXQvW2yTEGmEYCMiinnFpjR4Rb0GDWc3ARqRlwSnTiqwj/su16p2aR8rZpP4c6bv9ycG453mL6wWAWk+6oAvn2"
    "1xGl44qE6AqcHGHiYzyeUUm8Pe6Io/rOR92b8KOt88/La94Z9s3VaHPOMM/Sj/rS/AUhdux8lEkbd8TWwfo6jdBAc3zGve0nR5TTAgMBAAGjQj"
    "BAMB0GA1UdDgQWBBTdxwHKnjuPCrhnGr1JbV6yd9VxHjAPBgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwICBDANBgkqhkiG9w0BAQsFAAOC"
    "AQEAWFbT9Uy+yssvL7fSOqkNd09/heqivAl1+EL3Jc7Cvt3ND5Bq+h87mnDQU9OzLcYpzY/0tub72CICegnbewUY9HPhySjPLVcTWwMPKQdRCU"
    "8hhdldw56gYAE7lyZtXcuwM8aNa26Kuqvanbi6eidgzBNLAX9ncwXWq5mMvt3kCxAKBys3nSdeNzA8ALb/JPAgFdEye8HxGw0zDMvuUnKUt2Rl"
    "0msAWOUcyVt2PJ30x0Ed+2M9LwPIB7/0m9qsYtneYkVt9qB74tvJCnBaYGS0mAlX/O+yRw4WbypbGc4NpG2Yo42w8cGsvs9H3XPX/De9nf4GuK"
    "VcAHbBV2X6WkcPzQ==";
constexpr string_view cert_pss =
    "MIIDVjCCAgqgAwIBAgIUdmTsQU7nQ3fzNALukvu8xQbkTFYwQQYJKoZIhvcNAQEKMDSgDzANBglghkgBZQMEAgEFAKEcMBoGCSqGSIb3DQEBCD"
    "ANBglghkgBZQMEAgEFAKIDAgEgMA4xDDAKBgNVBAMMA3BzczAgFw0yNjEyMjgwNzI3MjdaGA8yMTI2MTIwNDA3MjcyN1owDjEMMAoGA1UEAwwD"
    "cHNzMIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEA3hpy7Oi0xSqIWGFLv0CoRPLgAJzSEAZWNRMykc8gX9hZihXzGfyC5C20S1pEhJ"
    "l9eqlEs+i0/TepXeULOHGXH2xY5Xh0ik9lw/+u9ESbP1TWv12UDrNHlAOktyfYfUrZ2oQgJpHEtX+fd5c3k8DE6IK6/fbIF0L1tskxBphGAjIo"
    "p5xaY0eEW9Bg1nNwEakZcEp04qsI/7LteqdmkfK2aT+HOm7/cnBuOd5i+sFgFpPuqAL59tcRpeOKhOgKnBxh4mM8nlFJvD3uiKP6zkfdm/Cjrf"
    "PPy2veGfbN1WhzzjDP0o/60vwFIXbsfJRJG3fE1sH6Oo3QQHN8xr3tJ0eU0wIDAQABo0IwQDAdBgNVHQ4EFgQU3ccByp47jwq4Zxq9SW1esnfV"
    "cR4wDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8EBAMCAgQwQQYJKoZIhvcNAQEKMDSgDzANBglghkgBZQMEAgEFAKEcMBoGCSqGSIb3DQEBCD"
    "ANBglghkgBZQMEAgEFAKIDAgEgA4IBAQAlqkcwMvDNlOjlUnNAYRO8Dymsp7M+KP8N6og/TJssT/vKpgipdirVYRSQRL9UmPUhsLet5csoYg7H"
    "cuox4sf+/JNNyeSJikApI7zDMbHakhjPRro+RwkvO7AlPzfK9SH5+qmSlqveKY0+QP+AFqGULSjDgDhk0jHAFlKuEnj6mI1byuDa1jYuKqSHgc"
    "GqmembEc5yKJNw2s/tauW9/9/llHsGBE4jT47Hz+JnftyXtoUXHvYHQQecqaj6Ryi1K5beamCNpp/ShYYGrbJ2bZNJN0Yvq17MjTAaHy1wU/nz"
    "NjmSpRQ98lFkMOCrL5LsD7DqIyNU+zAtIQfZcbjta+eJ";
constexpr string_view cert_pss_short_salt =
    "MIIDUDCCAgmgAwIBAgIUH67yyMyv17BF5Xc4uyqDT7wLVJIwPAYJKoZIhvcNAQEKMC+gDzANBglghkgBZQMEAgEFAKEcMBoGCSqGSIb3DQEBCD"
    "ANBglghkgBZQMEAgEFADAQMQ4wDAYDVQQDDAVwc3MyMDAgFw0yNjEyMjgwNzI3MjdaGA8yMTI2MTIwNDA3MjcyN1owEDEOMAwGA1UEAwwFcHNz"
    "MjAwggEiMA0GCSqGSIb3DQEBAQUAA4IBDwAwggEKAoIBAQDeGnLs6LTFKohYYUu/QKhE8uAAnNIQBlY1EzKRzyBf2FmKFfMZ/ILkLbRLWkSEmX"
    "16qUSz6LT9N6ld5Qs4cZcfbFjleHSKT2XD/670RJs/VNa/XZQOs0eUA6S3J9h9StnahCAmkcS1f593lzeTwMTogrr99sgXQvW2yTEGmEYCMiin"
    "nFpjR4Rb0GDWc3ARqRlwSnTiqwj/su16p2aR8rZpP4c6bv9ycG453mL6wWAWk+6oAvn21xGl44qE6AqcHGHiYzyeUUm8Pe6Io/rOR92b8KOt88"
    "/La94Z9s3VaHPOMM/Sj/rS/AUhdux8lEkbd8TWwfo6jdBAc3zGve0nR5TTAgMBAAGjQjBAMB0GA1UdDgQWBBTdxwHKnjuPCrhnGr1JbV6yd9Vx"
    "HjAPBgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwICBDA8BgkqhkiG9w0BAQowL6APMA0GCWCGSAFlAwQCAQUAoRwwGgYJKoZIhvcNAQEIMA"
    "0GCWCGSAFlAwQCAQUAA4IBAQCZrIzmENB7p93RFI7X9Wdo2CL/jP+kDP3F3oZKN31bC6SCg+/AGTda5bTr9/fK09xG0jmlWKzywyKsMeW42RgK"
    "8XYNbk0QeNUfs4rRZGKeeYy3wRaCwLI0O4LVzMhAHzAVk0VqAKxdQMn3H1fZXVXk4cZ1No+Dyt2N2lq3U3hlZWYA5gcRqSIMIgsSo+scUIO1rF"
    "hnatWGRyqMT/JFE6EhP7Sx3iP3EYUWoon1ZWS/IXI1mV8hlG0r2WeHWBQXteLYsMezJvJEd3gl7XvT1nPTCp2Go0hBtC+aZ1wwruE87kGT7M6O"
    "R+jbUvQO+Jjbn2Vl4a0ypASsNg8xjtdxUM0N";
constexpr string_view leaf_by_rsa =
    "MIICQTCCASmgAwIBAgIUTaSh5RgU8azCvzuCXgY39gf4zjMwDQYJKoZIhvcNAQENBQAwDjEMMAoGA1UEAwwDcnNhMCAXDTI2MTIyODA3MjcyN1"
    "oYDzIxMjYxMjA0MDcyNzI3WjAPMQ0wCwYDVQQDDARsZWFmMHYwEAYHKoZIzj0CAQYFK4EEACIDYgAE/H12SUYz/D6RC8Nne3Hedejn43kLpGv8"
    "UnYDcKAEKSUvrKZN2lRUuH4WPIvW7RtbW1/YDYbfiwfnLlDcoDI1w0/qUaR1YjiSLOlOyrTTkIRDToYLbehhw/AK/l4iBX3Wo0IwQDAdBgNVHQ"
    "4EFgQUqcpX7OsgiyFvPDcLaEC8ZVsCEpUwHwYDVR0jBBgwFoAU3ccByp47jwq4Zxq9SW1esnfVcR4wDQYJKoZIhvcNAQENBQADggEBAI9tPDX5"
    "IpZchsdNhct4ExIzcBf6qSebzVPQmKbvZsXUmjKOOndeA18KvK5KBdKskJP1tMPXLeo9XD61Wiw6dKlpht6W979UhuHQHTSzj/GOcw1MayQ9Ga"
    "R8/ujqipvK3ty86/T/AD3n2XFPm85H3s1slJwd7x1NqTecHZNyrKuYdUXZZX7RwJ14j5E1zTNzZQ+miz1pWqm98UjealgIXrqC++Wn+hO8ci7i"
    "UAV3Js1gA2fqX4LT+hcBJYitQU6PKWfETDR1QFFkewvZcgPAZbXAPmt/DpCUwurNhUXEEaAE6aCtN0JIxK1W/fSBIQhXVPOnZ/2AOdsJ+ZbpoN"
    "vr4oY=";
constexpr string_view leaf_by_p384 =
    "MIIBojCCASegAwIBAgIUOQPVBxT96bFvvkMciQb1EeleV1UwCgYIKoZIzj0EAwIwDzENMAsGA1UEAwwEcDM4NDAgFw0yNjEyMjgwNzI3MjdaGA"
    "8yMTI2MTIwNDA3MjcyN1owDzENMAsGA1UEAwwEbGVhZjB2MBAGByqGSM49AgEGBSuBBAAiA2IABPx9dklGM/w+kQvDZ3tx3nXo5+N5C6Rr/FJ2"
    "A3CgBCklL6ymTdpUVLh+FjyL1u0bW1tf2A2G34sH5y5Q3KAyNcNP6lGkdWI4kizpTsq005CEQ06GC23oYcPwCv5eIgV91qNCMEAwHQYDVR0OBB"
    "YEFKnKV+zrIIshbzw3C2hAvGVbAhKVMB8GA1UdIwQYMBaAFKnKV+zrIIshbzw3C2hAvGVbAhKVMAoGCCqGSM49BAMCA2kAMGYCMQDUZH+ajcFR"
    "76rqH+WGnbOrn9/bOnMIUtFMKnHw3nFnbBLvNrbTLdzTjOKmdNWYGwUCMQCEtJq2mlbUlXnejnxOiJ1MfMdiOSDJY6RZzRFZqYqqT9JSu51wW2"
    "S2JQrxpmkekYc=";

blob decode(string_view text) {
  blob out;
  EXPECT_TRUE(out.try_resize(text.size()));
  const auto n = reloco::base64_decode(text, out);
  EXPECT_TRUE(n);
  EXPECT_TRUE(out.try_resize(n.value_or(0)));
  return out;
}
span<const std::byte> message() { return string_view("RSA in reloco").as_bytes(); }

reloco::sha256_digest digest256() { return reloco::sha256(message()).value_or(reloco::sha256_digest{}); }
reloco::sha384_digest digest384() { return reloco::sha384(message()).value_or(reloco::sha384_digest{}); }
reloco::sha512_digest digest512() { return reloco::sha512(message()).value_or(reloco::sha512_digest{}); }

struct RELOCO_POINTER example {
  string_view key;
  string_view signature;
  rsa_padding padding;
  reloco::detail::hash_kind hash;
};
using reloco::detail::hash_kind;
constexpr reloco::array<example, 8> examples{
    example{key_2048, pkcs1_2048, rsa_padding::pkcs1, hash_kind::sha256},
    example{key_2048, pss_2048, rsa_padding::pss, hash_kind::sha256},
    example{key_3072, pkcs1_3072, rsa_padding::pkcs1, hash_kind::sha384},
    example{key_3072, pss_3072, rsa_padding::pss, hash_kind::sha384},
    example{key_4096, pkcs1_4096, rsa_padding::pkcs1, hash_kind::sha512},
    example{key_4096, pss_4096, rsa_padding::pss, hash_kind::sha512},
    example{key_2049, pss_2049, rsa_padding::pss, hash_kind::sha256},
    example{key_2053, pss_2053, rsa_padding::pss, hash_kind::sha256},
};

reloco::result<void> check(rsa_verifier &rsa, const rsa_public_key &key, rsa_padding padding, hash_kind hash,
                           span<const std::byte> signature) {
  if (hash == hash_kind::sha256) {
    return rsa.verify_digest(key, padding, digest256(), signature);
  }
  if (hash == hash_kind::sha384) {
    return rsa.verify_digest(key, padding, digest384(), signature);
  }
  return rsa.verify_digest(key, padding, digest512(), signature);
}

/** The PSA of Mbed TLS takes no keys whose bits are no multiple of 8. */
bool is_left_out(const example &e) {
#if defined(RELOCO_CRYPTO_MBEDTLS)
  return e.key == key_2049 || e.key == key_2053;
#else
  (void)e;
  return false;
#endif
}

} // namespace

TEST(Rsa, Examples) {
  rsa_verifier rsa;
  for (const example &e : examples) {
    if (is_left_out(e)) {
      continue;
    }
    const blob der = decode(e.key);
    const blob signature = decode(e.signature);
    const auto key = rsa_public_key::parse(der);
    ASSERT_TRUE(key);
    EXPECT_TRUE(check(rsa, *key, e.padding, e.hash, signature)) << signature.size();
    EXPECT_TRUE(check(rsa, *key, e.padding, e.hash, signature)) << "again";
    const auto other = e.padding == rsa_padding::pss ? rsa_padding::pkcs1 : rsa_padding::pss;
    EXPECT_EQ(check(rsa, *key, other, e.hash, signature).error(), error::security_violation);
    const auto hash = e.hash == hash_kind::sha256 ? hash_kind::sha384 : hash_kind::sha256;
    EXPECT_EQ(check(rsa, *key, e.padding, hash, signature).error(), error::security_violation);
  }
}

TEST(Rsa, RefusesChanges) {
  rsa_verifier rsa;
  for (const example &e : examples) {
    const blob der = decode(e.key);
    const auto key = rsa_public_key::parse(der);
    ASSERT_TRUE(key);
    for (const std::size_t at : {std::size_t{0}, std::size_t{100}, std::size_t{255}}) {
      blob signature = decode(e.signature);
      signature[at] ^= std::byte{1};
      EXPECT_EQ(check(rsa, *key, e.padding, e.hash, signature).error(), error::security_violation) << at;
    }
    blob nothing = decode(e.signature);
    for (std::byte &b : nothing) {
      b = std::byte{0};
    }
    EXPECT_FALSE(check(rsa, *key, e.padding, e.hash, nothing));
    nothing[nothing.size() - 1] = std::byte{1};
    EXPECT_FALSE(check(rsa, *key, e.padding, e.hash, nothing));
    for (std::byte &b : nothing) {
      b = std::byte{0xFF};
    }
    EXPECT_FALSE(check(rsa, *key, e.padding, e.hash, nothing));
    const blob good = decode(e.signature);
    EXPECT_FALSE(check(rsa, *key, e.padding, e.hash, span<const std::byte>(good).first(good.size() - 1)));
    EXPECT_FALSE(check(rsa, *key, e.padding, e.hash, {}));
  }
}

TEST(Rsa, TheSaltHasTheSizeOfTheDigest) {
  rsa_verifier rsa;
  const blob der = decode(key_2048);
  const auto key = rsa_public_key::parse(der);
  ASSERT_TRUE(key);
  const blob signature = decode(pss_2048_short_salt);
  EXPECT_FALSE(check(rsa, *key, rsa_padding::pss, hash_kind::sha256, signature));
}

TEST(Rsa, RefusesOtherKeys) {
  rsa_verifier rsa;
  const blob der = decode(key_2048);
  const blob signature = decode(pkcs1_2048);
  const auto key = rsa_public_key::parse(der);
  ASSERT_TRUE(key);
  auto refused = [&](span<const std::byte> modulus, span<const std::byte> exponent) {
    return check(rsa, {modulus, exponent}, rsa_padding::pkcs1, hash_kind::sha256, signature).error() ==
           error::invalid_argument;
  };
  const auto modulus = key->modulus;
  EXPECT_TRUE(refused(modulus.first(255), key->exponent)); // small
  EXPECT_TRUE(refused({}, key->exponent));
  EXPECT_TRUE(refused(modulus, {}));
  EXPECT_TRUE(refused(modulus, reloco::array<std::byte, 1>{std::byte{1}}.as_span())); // anybody can sign
  EXPECT_TRUE(refused(modulus, reloco::array<std::byte, 1>{std::byte{4}}.as_span())); // even
  EXPECT_TRUE(refused(modulus, modulus.first(5)));
  blob even;
  ASSERT_TRUE(even.try_assign(modulus));
  even[even.size() - 1] &= std::byte{0xFE};
  EXPECT_TRUE(refused(even, key->exponent));
  blob large;
  ASSERT_TRUE(large.try_resize(513));
  for (std::byte &b : large) {
    b = std::byte{0xFF};
  }
  EXPECT_TRUE(refused(large, key->exponent));
}

TEST(Rsa, KeysInDer) {
  blob der = decode(key_2048);
  EXPECT_FALSE(rsa_public_key::parse(span<const std::byte>(der).first(der.size() - 1)));
  EXPECT_FALSE(rsa_public_key::parse({}));
  const auto key = rsa_public_key::parse(der);
  ASSERT_TRUE(key);
  EXPECT_EQ(key->modulus.size(), 256U);
  EXPECT_EQ(key->exponent.size(), 3U);
  reloco::detail::rsa_key_der again; // what some libraries are given
  again.set(key->modulus, key->exponent);
  ASSERT_EQ(again.bytes().size(), der.size());
  for (std::size_t i = 0; i < der.size(); ++i) {
    EXPECT_EQ(again.bytes()[i], der[i]) << i;
  }
  reloco::detail::rsa_key_der small;
  const reloco::array<std::byte, 130> ones = [] {
    reloco::array<std::byte, 130> a{};
    a.as_span().fill(std::byte{0x7F});
    return a;
  }();
  small.set(ones.as_span(), key->exponent);
  const auto read = rsa_public_key::parse(small.bytes());
  ASSERT_TRUE(read);
  EXPECT_EQ(read->modulus.size(), 130U);
}

TEST(Rsa, OwnCodeAgrees) {
  reloco::detail::soft_rsa_engine own;
  const blob der = decode(key_2049);
  blob signature = decode(pss_2049);
  const auto key = rsa_public_key::parse(der);
  const auto digest = reloco::sha256(message());
  ASSERT_TRUE(key && digest);
  reloco::detail::rsa_question q;
  q.modulus = key->modulus;
  q.exponent = key->exponent;
  q.padding = rsa_padding::pss;
  q.digest = digest->as_span();
  q.signature = signature;
  EXPECT_TRUE(own.verify(q));
}

TEST(Rsa, Certificates) {
  rsa_verifier rsa;
  const blob rsa_der = decode(cert_rsa);
  const blob pss_der = decode(cert_pss);
  const blob leaf_der = decode(leaf_by_rsa);
  const auto ca = x509_certificate::parse(rsa_der);
  const auto pss = x509_certificate::parse(pss_der);
  const auto leaf = x509_certificate::parse(leaf_der);
  ASSERT_TRUE(ca && pss && leaf);
  EXPECT_EQ(pss->signature_kind(), reloco::x509_signature_kind::rsa_pss_sha256);
  EXPECT_TRUE(reloco::x509_check_issued(*ca, *ca, rsa));
  EXPECT_TRUE(reloco::x509_check_issued(*pss, *pss, rsa));
  EXPECT_TRUE(reloco::x509_check_issued(*leaf, *ca, rsa));
  EXPECT_EQ(reloco::x509_check_issued(*leaf, *pss, rsa).error(), error::security_violation); // another name
  EXPECT_TRUE(reloco::x509_check_signature(*leaf, pss->public_key(), rsa));                  // but the same key
  EXPECT_EQ(reloco::x509_check_issued(*leaf, *ca).error(), error::unsupported_operation);    // without a verifier
  EXPECT_EQ(reloco::x509_check_signature(*ca, leaf->public_key(), rsa).error(), error::unsupported_operation);

  const blob other_der = decode(cert_pss_short_salt);
  const auto other = x509_certificate::parse(other_der);
  ASSERT_TRUE(other);
  EXPECT_EQ(other->signature_kind(), reloco::x509_signature_kind::rsa_pss);
  EXPECT_EQ(reloco::x509_check_issued(*other, *other, rsa).error(), error::unsupported_operation);

  blob forged = decode(leaf_by_rsa);
  forged[300] ^= std::byte{1};
  if (const auto f = x509_certificate::parse(forged); f) {
    EXPECT_FALSE(reloco::x509_check_signature(*f, ca->public_key(), rsa));
  }
}

TEST(Rsa, CertificatesWithP384) {
  const blob ca_der = decode(cert_p384);
  const blob leaf_der = decode(leaf_by_p384); // with SHA-256
  const auto ca = x509_certificate::parse(ca_der);
  const auto leaf = x509_certificate::parse(leaf_der);
  ASSERT_TRUE(ca && leaf);
  if (reloco::can_verify_ecdsa_p384) {
    EXPECT_TRUE(reloco::x509_check_issued(*ca, *ca));
    EXPECT_TRUE(reloco::x509_check_issued(*leaf, *ca));
    EXPECT_TRUE(reloco::x509_check_signature(*leaf, leaf->public_key())); // the test uses one key for both
  } else {
    EXPECT_EQ(reloco::x509_check_issued(*ca, *ca).error(), error::unsupported_operation);
  }
  EXPECT_FALSE(ca->public_key().rsa());
  EXPECT_FALSE(ca->public_key().p256());
}

#endif
