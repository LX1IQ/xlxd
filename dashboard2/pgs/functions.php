<?php
// Copyright (c) 2026 Luc Engelmann (LX1IQ)
// Maintenance and further development of XLX.

function GetSystemUptime() {
   $out = exec("uptime");
   return substr($out, 0, strpos($out, ","));
}

function Debug($message) {
   echo '<br><hr><pre>';
   print_r($message);
   echo '</pre><hr><br>';
}

// Epoch fields are authoritative. Only an absent field permits legacy parsing.
// Field names are fixed by LoadXML, and each search is confined to one row.
function ReadEventTime($xml, $row, $field) {
    if (stripos($row, $field.'E') === false) return $xml->GetElement($row, $field);

    $tag = $field.'Epoch';
    // Count only markup names. A trailing partial Epoch suffix is ambiguous,
    // so reject it as truncated markup instead of using the legacy time.
    $markers = preg_match_all('~<\s*/?\s*'.$field.
        '(?:Epoch(?![a-z0-9_.:-])|(?:E|Ep|Epo|Epoc)(?=\s*(?:<|\z)))~i', $row);
    if ($markers === 0) return $xml->GetElement($row, $field);

    if ($markers !== 2 ||
        !preg_match('~<'.$tag.'>(0|[1-9][0-9]{0,11})</'.$tag.'>~', $row, $match)) {
        return false;
    }
    // Reject native integer overflow and values beyond year 9999 (e.g. milliseconds).
    $seconds = filter_var($match[1], FILTER_VALIDATE_INT);
    return $seconds !== false && $seconds <= 253402300799 ? $seconds : false;
}

function ParseTime($Input) {
    if (is_int($Input)) return $Input >= 0 && $Input <= 253402300799 ? $Input : false;

    // Legacy XLXD "%A %c" text has no zone. Keep PHP's local interpretation.
    if (!is_string($Input) || !preg_match(
        '~\A\s*[a-z]+\s+[a-z]{3}\s+([a-z]{3})\s+([0-9]{1,2})\s+'.
        '([0-9]{2}):([0-9]{2}):([0-9]{2})\s+([0-9]{4})\s*\z~i', $Input, $parts)) {
        return false;
    }
    static $months = array('jan'=>1, 'feb'=>2, 'mar'=>3, 'apr'=>4, 'may'=>5, 'jun'=>6,
                           'jul'=>7, 'aug'=>8, 'sep'=>9, 'oct'=>10, 'nov'=>11, 'dec'=>12);
    $name = strtolower($parts[1]);
    if (!isset($months[$name])) return false;
    $month = $months[$name];
    $day = (int)$parts[2];
    $year = (int)$parts[6];
    if ($year < 1969 || !checkdate($month, $day, $year) ||
        $parts[3] > 23 || $parts[4] > 59 || $parts[5] > 59) return false;

    $stamp = mktime((int)$parts[3], (int)$parts[4], (int)$parts[5], $month, $day, $year);
    return $stamp !== false && $stamp >= 0 ? $stamp : false;
}

function EventDate($stamp, $now) {
    return is_int($stamp) && $stamp >= 0 && $stamp <= $now ? date('d.m.Y H:i', $stamp) : '—';
}

function LinkedFor($start, $now) {
    if (!is_int($start) || $start < 0 || $start > $now) return '—';
    return FormatSeconds($now - $start).' s';
}

function FormatSeconds($seconds) {
    // Keep the historical magnitude for service uptime. LinkedFor checks the sign first.
    // Split before abs so PHP_INT_MIN never becomes a float.
    $seconds = (int)$seconds;
    $days = intdiv($seconds, 86400);
    $remainder = $seconds % 86400;
    $seconds = abs($remainder);
    return sprintf('%d days %02d:%02d:%02d', abs($days),
                   intdiv($seconds, 3600), intdiv($seconds, 60) % 60, $seconds % 60);
}

function CreateCode ($laenge) {   
	$zeichen = "1234567890abcdefghijklmnopqrstuvwyxzABCDEFGHIJKLMNAOPQRSTUVWYXZ";   
	$out = "";
	for ($i=1;$i<=$laenge;$i++){ 
		$out .= $zeichen[mt_rand(0,(strlen($zeichen)-1))];       
	}         
	return $out;  
}

function SafeOutput($string, $encoding = 'UTF-8') {
    return htmlspecialchars($string, ENT_QUOTES | ENT_HTML5, $encoding);
}

function SafeOutputAttr($string, $encoding = 'UTF-8') {
    // Extra safe for attributes
    return htmlspecialchars($string, ENT_QUOTES | ENT_HTML5, $encoding);
}

function GenerateCSRFToken() {
    if (!isset($_SESSION)) {
        session_start();
    }
    if (!isset($_SESSION['csrf_token'])) {
        $_SESSION['csrf_token'] = bin2hex(random_bytes(32));
    }
    return $_SESSION['csrf_token'];
}

function ValidateCSRFToken($token) {
    if (!isset($_SESSION)) {
        session_start();
    }
    return isset($_SESSION['csrf_token']) && hash_equals($_SESSION['csrf_token'], $token);
}

?>
