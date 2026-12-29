// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
package app.quesail.jdbc;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.sql.Driver;
import java.sql.SQLException;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.function.Function;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;

final class GaussDriverResolver {
    @FunctionalInterface
    interface DriverLoader<T> {
        T load(String className) throws Exception;
    }

    record Resolved<T>(T loaded, String driverClass, String url) {}

    private static final List<String> GAUSS_REQUEST_CLASSES = List.of(
        "com.huawei.gaussdb.jdbc.Driver",
        "com.huawei.opengauss.jdbc.Driver",
        "com.huawei.gauss200.jdbc.Driver",
        "org.opengauss.Driver"
    );

    private static final List<String> FALLBACK_CLASSES = List.of(
        "com.huawei.gaussdb.jdbc.Driver",
        "com.huawei.opengauss.jdbc.Driver",
        "com.huawei.gauss200.jdbc.Driver",
        "org.opengauss.Driver",
        "org.postgresql.Driver"
    );

    private static final List<String> GAUSS_URL_PREFIXES = List.of(
        "jdbc:gaussdb:",
        "jdbc:opengauss:",
        "jdbc:postgresql:"
    );

    private GaussDriverResolver() {}

    static boolean isGaussFamilyDriverClass(String driverClass) {
        return driverClass != null && GAUSS_REQUEST_CLASSES.contains(driverClass);
    }

    static boolean isCompatibleGaussCandidate(String className) {
        if (className == null || className.isEmpty()) return false;
        if (FALLBACK_CLASSES.contains(className)) return true;
        String lower = className.toLowerCase(Locale.ROOT);
        return lower.contains("gauss") || lower.contains("postgresql");
    }

    static List<String> candidateDriverClasses(Path jar, String requestedClass) {
        Set<String> candidates = new LinkedHashSet<>();
        if (jar != null) {
            try (JarFile jarFile = new JarFile(jar.toFile())) {
                JarEntry entry = jarFile.getJarEntry("META-INF/services/java.sql.Driver");
                if (entry != null) {
                    try (BufferedReader reader = new BufferedReader(
                            new InputStreamReader(jarFile.getInputStream(entry), StandardCharsets.UTF_8))) {
                        String line;
                        while ((line = reader.readLine()) != null) {
                            int comment = line.indexOf('#');
                            if (comment >= 0) line = line.substring(0, comment);
                            String name = line.trim();
                            if (isCompatibleGaussCandidate(name)) candidates.add(name);
                        }
                    }
                }
            } catch (IOException ignored) {
                // Fall through to the built-in Gauss/openGauss/PostgreSQL driver class list.
            }
        }
        candidates.addAll(FALLBACK_CLASSES);
        if (requestedClass != null) candidates.remove(requestedClass);
        return new ArrayList<>(candidates);
    }

    static String adaptUrl(Driver driver, String driverClass, String url, boolean driverChanged) {
        if (url == null || driver == null) return url;
        if (acceptsQuietly(driver, url)) return url;
        String lowerUrl = url.toLowerCase(Locale.ROOT);
        String matchedPrefix = null;
        for (String prefix : GAUSS_URL_PREFIXES) {
            if (lowerUrl.startsWith(prefix)) {
                matchedPrefix = prefix;
                break;
            }
        }
        if (matchedPrefix == null) return url;
        String suffix = url.substring(matchedPrefix.length());
        String lowerClass = driverClass == null ? "" : driverClass.toLowerCase(Locale.ROOT);
        List<String> preferences;
        if (lowerClass.contains("opengauss")) {
            preferences = List.of("jdbc:opengauss:", "jdbc:gaussdb:", "jdbc:postgresql:");
        } else if (lowerClass.contains("postgresql")) {
            preferences = List.of("jdbc:postgresql:", "jdbc:opengauss:", "jdbc:gaussdb:");
        } else {
            preferences = List.of("jdbc:gaussdb:", "jdbc:opengauss:", "jdbc:postgresql:");
        }
        for (String prefix : preferences) {
            String candidate = prefix + suffix;
            if (acceptsQuietly(driver, candidate)) return candidate;
        }
        return driverChanged ? (preferences.get(0) + suffix) : url;
    }

    static <T> Resolved<T> resolve(Path jar, String requestedClass, String url,
                                   DriverLoader<T> loader,
                                   Function<T, Driver> driverExtractor) throws Exception {
        try {
            T loaded = loader.load(requestedClass);
            String finalUrl = isGaussFamilyDriverClass(requestedClass)
                ? adaptUrl(driverExtractor.apply(loaded), requestedClass, url, false)
                : url;
            return new Resolved<>(loaded, requestedClass, finalUrl);
        } catch (ClassNotFoundException initialError) {
            if (!isGaussFamilyDriverClass(requestedClass)) throw initialError;
            for (String candidate : candidateDriverClasses(jar, requestedClass)) {
                try {
                    T loaded = loader.load(candidate);
                    String finalUrl = adaptUrl(driverExtractor.apply(loaded), candidate, url, true);
                    return new Resolved<>(loaded, candidate, finalUrl);
                } catch (ClassNotFoundException ignored) {
                    // Try next compatible candidate class.
                }
            }
            throw initialError;
        }
    }

    private static boolean acceptsQuietly(Driver driver, String url) {
        try {
            return driver.acceptsURL(url);
        } catch (SQLException ignored) {
            return false;
        }
    }
}
