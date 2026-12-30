// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
package dm.jdbc.driver;

/** Test-only stub matching the reflective contract inspected by DamengTls.verify. */
public class DmdbConnection {
    public int sslEncrypt;

    public DmdbConnection(int sslEncrypt) {
        this.sslEncrypt = sslEncrypt;
    }
}
