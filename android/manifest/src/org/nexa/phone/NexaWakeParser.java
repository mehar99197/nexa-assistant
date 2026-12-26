package org.nexa.phone;

import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Pure wake-word matcher & command extractor mirroring C++ WakeWordParser.
 * Handles "Hey Nexa", "OK Nexa", "Nexa <command>", and fuzzy ASR phonetic variants
 * while rejecting unrelated ambient speech.
 */
public final class NexaWakeParser {
    public static final class Result {
        public final boolean matched;
        public final boolean hasCommand;
        public final String command;
        public final String matchedPhrase;

        Result(boolean matched, boolean hasCommand, String command, String matchedPhrase) {
            this.matched = matched;
            this.hasCommand = hasCommand;
            this.command = command == null ? "" : command;
            this.matchedPhrase = matchedPhrase == null ? "" : matchedPhrase;
        }
    }

    private static final Pattern GREETING_WAKE = Pattern.compile(
            "^(?:(?:um+|uh+|oh+|well|so|listen|suno|bhai|yaar)\\s+){0,2}"
                    + "((?:hey|hay|he|hi|hello|ok|okay|yo|oye|ae)\\s+"
                    + "(?:nexa|naksa|neksa|nexo|nexon|next\\s*a|nexus))"
                    + "(?:\\b|[\\s,.:;!?\\u2013\\u2014-]+|$)(.*)$",
            Pattern.CASE_INSENSITIVE | Pattern.UNICODE_CASE);

    private static final Pattern BARE_WAKE = Pattern.compile(
            "^(nexa|naksa|neksa)(?:\\b|[\\s,.:;!?\\u2013\\u2014-]+|$)(.*)$",
            Pattern.CASE_INSENSITIVE | Pattern.UNICODE_CASE);

    private static final Pattern LEAD_PUNCT = Pattern.compile("^[\\s,.:;!?\\u2013\\u2014-]+");
    private static final Pattern LEAD_FILLER = Pattern.compile(
            "^(?:please|plz|can you|could you|kindly|zara)\\s+",
            Pattern.CASE_INSENSITIVE | Pattern.UNICODE_CASE);

    private NexaWakeParser() {}

    public static Result parse(String utterance) {
        if (utterance == null) {
            return new Result(false, false, "", "");
        }
        String trimmed = utterance.trim();
        if (trimmed.isEmpty()) {
            return new Result(false, false, "", "");
        }

        Matcher m = GREETING_WAKE.matcher(trimmed);
        if (m.matches()) {
            String phrase = normalizeSpace(m.group(1)).toLowerCase(Locale.ROOT);
            String cmd = cleanTrailingCommand(m.group(2));
            return new Result(true, !cmd.isEmpty(), cmd, phrase);
        }

        m = BARE_WAKE.matcher(trimmed);
        if (m.matches()) {
            String phrase = normalizeSpace(m.group(1)).toLowerCase(Locale.ROOT);
            String cmd = cleanTrailingCommand(m.group(2));
            return new Result(true, !cmd.isEmpty(), cmd, phrase);
        }

        return new Result(false, false, "", "");
    }

    private static String cleanTrailingCommand(String raw) {
        if (raw == null) {
            return "";
        }
        String s = LEAD_PUNCT.matcher(raw.trim()).replaceFirst("").trim();
        Matcher filler = LEAD_FILLER.matcher(s);
        if (filler.find()) {
            String rest = s.substring(filler.end()).trim();
            if (!rest.isEmpty()) {
                s = rest;
            }
        }
        return s;
    }

    private static String normalizeSpace(String s) {
        if (s == null) {
            return "";
        }
        return s.trim().replaceAll("\\s+", " ");
    }
}
