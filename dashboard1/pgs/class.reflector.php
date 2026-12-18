<?php
// Copyright (c) 2026 Luc Engelmann (LX1IQ)
// Maintenance and further development of XLX.

class xReflector {
   
   public $Nodes                    = null;
   public $Stations                 = null;
   public $Peers                    = null;
   private $Flagarray               = null;
   private $Flagarray_DXCC          = null;
   private $Flagfile                = null;
   private $CallingHomeActive       = null;
   private $CallingHomeHash         = null;
   private $CallingHomeDashboardURL = null;
   private $CallingHomeServerURL    = null;
   private $ReflectorName           = null;
   private $ServiceUptime           = null;
   private $ProcessIDFile           = null;
   private $EchoModule = null;
   private $EchoLabel = null;
   private $EchoStatus = null;
   private $XMLContent              = null;
   private $XMLFile                 = null;
   private $ServiceName             = null;
   private $Version                 = null;
   private $ReleaseVersion = null;
   private $CallingHomeCountry      = null;
   private $CallingHomeComment      = null;
   private $CallingHomeOverrideIP   = null;
   private $Transferinterlink       = null;
   private $Interlinkfile           = null;
   public $Interlinks               = null;
   private $InterlinkXML            = null;
   private $ReflectorXML            = null;
   
   public function __construct() {
      $this->Nodes             = array();
      $this->Stations          = array();
      $this->Peers             = array();
      $this->Interlinks        = array();
      $this->Transferinterlink = false;
   }
   
   public function LoadXML() {
      $this->Version = '';
      $this->ReleaseVersion = null;
      $this->EchoModule = null;
      $this->EchoLabel = null;
    if ($this->XMLFile != null) {
        $handle = fopen($this->XMLFile, 'r');
        if (!$handle) return false;
        // A rename can change the pathname while this handle still reads the old report.
        $info = fstat($handle);
        $size = $info !== false ? $info['size'] : 0;
        $content = false;
        if (is_int($size) && $size > 0 && ($info['mode'] & 0170000) === 0100000) {
           $content = stream_get_contents($handle, $size);
        }
        fclose($handle);
        if ($content === false || strlen($content) !== $size) return false;
        $this->XMLContent = $content;

        # XLX alphanumeric naming...
        $this->ServiceName = substr($this->XMLContent, strpos($this->XMLContent, "<XLX")+4, 3);
        
        // Validate service name
        if (!preg_match('/^[a-zA-Z0-9]{3}$/', $this->ServiceName)) {
            $this->ServiceName = null;
            return false;
        }

        $this->ReflectorName = "XLX".$this->ServiceName;
        
        $LinkedPeersName = "XLX".$this->ServiceName."  linked peers";
        $LinkedNodesName = "XLX".$this->ServiceName."  linked nodes";
        $LinkedUsersName = "XLX".$this->ServiceName."  heard users";
        
        $XML = new ParseXML();
        
        $AllNodesString = $XML->GetElement($this->XMLContent, $LinkedNodesName);
        $tmpNodes = $XML->GetAllElements($AllNodesString, "NODE");
        
        for ($i=0;$i<count($tmpNodes);$i++) {
            $Node = new Node(
                $XML->GetElement($tmpNodes[$i], 'Callsign'), 
                $XML->GetElement($tmpNodes[$i], 'IP'), 
                $XML->GetElement($tmpNodes[$i], 'LinkedModule'), 
                $XML->GetElement($tmpNodes[$i], 'Protocol'), 
                ReadEventTime($XML, $tmpNodes[$i], 'ConnectTime'),
                ReadEventTime($XML, $tmpNodes[$i], 'LastHeardTime'),
                CreateCode(16)
            );
            $this->AddNode($Node);
        }
        
        $AllStationsString = $XML->GetElement($this->XMLContent, $LinkedUsersName);
        $tmpStations = $XML->GetAllElements($AllStationsString, "STATION");
        for ($i=0;$i<count($tmpStations);$i++) {
            $Station = new Station(
                $XML->GetElement($tmpStations[$i], 'Callsign'), 
                $XML->GetElement($tmpStations[$i], 'Via node'), 
                $XML->GetElement($tmpStations[$i], 'Via peer'), 
                ReadEventTime($XML, $tmpStations[$i], 'LastHeardTime'),
                $XML->GetElement($tmpStations[$i], 'On module')
            );
            $this->AddStation($Station, false);
        }
        
        $AllPeersString = $XML->GetElement($this->XMLContent, $LinkedPeersName);
        $tmpPeers = $XML->GetAllElements($AllPeersString, "PEER");
        for ($i=0;$i<count($tmpPeers);$i++) {
            $Peer = new Peer(
                $XML->GetElement($tmpPeers[$i], 'Callsign'), 
                $XML->GetElement($tmpPeers[$i], 'IP'), 
                $XML->GetElement($tmpPeers[$i], 'LinkedModule'), 
                $XML->GetElement($tmpPeers[$i], 'Protocol'), 
                ReadEventTime($XML, $tmpPeers[$i], 'ConnectTime'),
                ReadEventTime($XML, $tmpPeers[$i], 'LastHeardTime')
            );
            $this->AddPeer($Peer, false);
        }
        
        $this->ReadEcho($LinkedUsersName, $info['mtime']);
        $this->ReadVersion($XML);
    }
   }
   
   // The normal reader validates the section boundary and uniqueness in the
   // entire document. A tail read alone cannot establish either globally.
   private function ReadEcho($usersTag, $mtime) {
      $end = '</'.$usersTag.'>';
      $pos = strpos($this->XMLContent, $end);
      if ($pos === false || substr_count($this->XMLContent, '<Echo>') !== 1) return;
      $state = self::ParseEchoTrailer(substr($this->XMLContent, $pos + strlen($end)));
      if (!$state) return;

      $this->EchoModule = $state['module'];
      $this->EchoStatus = self::FreshReport($mtime) ? $state['status'] : 'UNKNOWN';
      $this->EchoLabel = 'PARROT '.$this->EchoStatus;
      if ($this->EchoStatus === 'BUSY' && isset($state['protocol'])) {
         $this->EchoLabel .= ' ('.$state['protocol'].')';
      }
   }

   private static function ParseEchoTrailer($trailer) {
      if (!preg_match('~\A\s*<Echo>\s*<Module>([A-Z])</Module>\s*'.
                      '<Status>(AVAILABLE|BUSY)</Status>\s*'.
                      '(?:<Protocol>([^<>]{1,16})</Protocol>\s*)?</Echo>\s*\z~', $trailer, $match)) return null;
      if ($match[2] === 'AVAILABLE' && isset($match[3])) return null;

      $state = array('module' => $match[1], 'status' => $match[2]);
      if (isset($match[3]) && in_array($match[3], array('DCS', 'DExtra', 'DPlus'), true)) {
         $state['protocol'] = $match[3];
      }
      return $state;
   }

   private static function FreshReport($mtime) {
      // Three regular 10 s publication periods, independent of reservation events.
      $age = time() - $mtime;
      return $age >= 0 && $age <= 30;
   }

   public static function ReadEchoStatus($path) {
      if (!is_string($path) || $path === '') return array('status' => 'UNAVAILABLE');
      $path = '/var/log/' . basename($path);
      if (!@is_file($path) || !@is_readable($path)) return array('status' => 'UNAVAILABLE');
      $handle = @fopen($path, 'rb');
      if (!$handle) return array('status' => 'UNAVAILABLE');
      try {
         $info = @fstat($handle);
         if (!$info || ($info['mode'] & 0170000) !== 0100000 || $info['size'] <= 0) {
            return array('status' => 'UNAVAILABLE');
         }
         if (!self::FreshReport($info['mtime'])) return array('status' => 'STALE');
         $length = min(512, $info['size']);
         if (@fseek($handle, $info['size'] - $length) !== 0) return array('status' => 'UNAVAILABLE');
         $tail = @stream_get_contents($handle, $length);
         if ($tail === false || strlen($tail) !== $length) return array('status' => 'UNAVAILABLE');
      } finally {
         fclose($handle);
      }

      // Only the final window is visible. Reject ambiguous or incomplete endings.
      if (preg_match_all('~</XLX[A-Za-z0-9]{3}  heard users>~', $tail, $ends, PREG_OFFSET_CAPTURE) !== 1) {
         return array('status' => 'MALFORMED');
      }
      $end = $ends[0][0];
      $trailer = substr($tail, $end[1] + strlen($end[0]));
      if (preg_match('~\A\s*\z~', $trailer) && strpos($tail, '<Echo>') === false) return array('status' => 'DISABLED');
      $state = self::ParseEchoTrailer($trailer);
      if (!$state || substr_count($tail, '<Echo>') !== 1) return array('status' => 'MALFORMED');
      return $state;
   }

   public function GetEchoModule() {
      return $this->EchoModule;
   }

   public function GetEchoIndicator($module) {
      if ($this->EchoModule === null || $module !== $this->EchoModule) return '';
      $color = $this->EchoStatus === 'AVAILABLE' ? 'green' : ($this->EchoStatus === 'BUSY' ? 'red' : 'gray');
      return '<br /><strong id="parrot-status" data-module="'.$module.'" style="color:'.$color.'">'.$this->EchoLabel.'</strong>';
   }

   private function ReadVersion($XML) {
      // CallingHome uses Version directly. Both display paths need safe text.
      $version = $XML->GetElement($this->XMLContent, 'Version');
      if (!is_string($version) || !preg_match('~\A[0-9]{1,3}(?:\.[0-9]{1,3}){2}\z~', $version)) return;
      $this->Version = $version;

      // Accept only a matching release in the header, before the XLX sections.
      if (preg_match('~</Version>\s*<ReleaseVersion>([A-Za-z0-9.-]{1,64})</ReleaseVersion>\s*<XLX~',
                     $this->XMLContent, $match) &&
          preg_match('~\A'.preg_quote($version, '~').'-(?:[A-Za-z0-9]+[.-])*[A-Za-z0-9]+\z~', $match[1])) {
         $this->ReleaseVersion = $match[1];
      }
   }

   public function GetVersion() {
      return $this->ReleaseVersion ?? $this->Version;
   }
   
   public function GetReflectorName() {
      return $this->ReflectorName;
   }
   
   public function SetXMLFile($XMLFile) {
    // Prevent path traversal
    $XMLFile = basename($XMLFile);
    $XMLFile = '/var/log/' . $XMLFile; // Force it to expected directory
    
    if (file_exists($XMLFile) && is_readable($XMLFile)) {
        $this->XMLFile = $XMLFile;
    }
    else {
        error_log("XML File ".$XMLFile." does not exist or is not readable");
        $this->XMLFile = null;
        $this->XMLContent = null;
    }
   }
   
   public function SetPIDFile($ProcessIDFile) {
    // Prevent path traversal
    $ProcessIDFile = basename($ProcessIDFile);
    $ProcessIDFile = '/var/log/' . $ProcessIDFile;
    
    if (file_exists($ProcessIDFile)) {
        $this->ProcessIDFile = $ProcessIDFile;
        $this->ServiceUptime = time() - filectime($ProcessIDFile);
    }
    else {
        $this->ProcessIDFile = null;
        $this->ServiceUptime = null;
    }
   }
   
   public function GetServiceUptime() {
      return $this->ServiceUptime;
   }
   
   public function SetFlagFile($Flagfile) {
    // Security: Only allow country.csv from the pgs directory
    $expectedFile = dirname(__FILE__) . '/country.csv';
    $realPath = realpath($Flagfile);
    
    // Must resolve to the exact expected file
    if ($realPath !== $expectedFile) {
        error_log("Flag file must be country.csv in pgs directory. Expected: " . $expectedFile . ", Got: " . $realPath);
        return false;
    }
    
    if (file_exists($realPath) && is_readable($realPath)) {
        $this->Flagfile = $realPath;
        return true;
    }
    
    error_log("Flag file not readable: " . $realPath);
    return false;
   }

   public function LoadFlags() {
      if ($this->Flagfile != null) {
         $this->Flagarray = array();
         $this->Flagarray_DXCC = array();
         $handle = fopen($this->Flagfile,"r");
         if ($handle) {
            $i = 0;
            while(!feof($handle)) {
               $row = fgets($handle,1024);
               $tmp = explode(";", $row);
         
               if (isset($tmp[0])) { $this->Flagarray[$i]['Country'] = $tmp[0]; } else { $this->Flagarray[$i]['Country'] = 'Undefined'; }
               if (isset($tmp[1])) { $this->Flagarray[$i]['ISO']     = $tmp[1]; } else { $this->Flagarray[$i]['ISO'] = "Undefined"; }
               //$this->Flagarray[$i]['DXCC']    = array();
               if (isset($tmp[2])) { 
                  $tmp2 = explode("-", $tmp[2]);
                  for ($j=0;$j<count($tmp2);$j++) {
                     //$this->Flagarray[$i]['DXCC'][] = $tmp2[$j];
                     $this->Flagarray_DXCC[ trim($tmp2[$j]) ] = $i;
                  }
               }
               $i++; 
            }
            fclose($handle);
         }
         return true;
      }
      return false;
   }
   
   public function AddNode($NodeObject) {
      if (is_object($NodeObject)) {
         $this->Nodes[] = $NodeObject;
      }
   }
   
   public function NodeCount() {
      return count($this->Nodes);
   }
   
   public function GetNode($ArrayIndex) {
      if (isset($this->Nodes[$ArrayIndex])) {
         return $this->Nodes[$ArrayIndex];
      }
      return false;
   }

   public function AddPeer($PeerObject) {
      if (is_object($PeerObject)) {
         $this->Peers[] = $PeerObject;
      }
   }
   
   public function PeerCount() {
      return count($this->Peers);
   }
   
   public function GetPeer($ArrayIndex) {
      if (isset($this->Peer[$ArrayIndex])) {
         return $this->Peer[$ArrayIndex];
      }
      return false;
   }

   public function AddStation($StationObject, $AllowDouble = false) {
      if (is_object($StationObject)) {
         
         if ($AllowDouble) {
            $this->Stations[] = $StationObject;
         }
         else {
            $FoundStationInList = false;
            $i                  = 0;
            
            $tmp = explode(" ", $StationObject->GetCallsign());
            $RealCallsign       = trim($tmp[0]);
            
            while (!$FoundStationInList && $i<$this->StationCount()) {
               if ($this->Stations[$i]->GetCallsignOnly() == $RealCallsign) {
                  $FoundStationInList = true;
               }
               $i++;
            }
            
            if (!$FoundStationInList) {
               if (strlen(trim($RealCallsign)) > 3) {
                  $this->Stations[] = $StationObject;
               }
            }
            
         }
      }
   }
      
   public function GetSuffixOfRepeater($Repeater, $LinkedModul, $StartWithIndex = 0) {
      $suffix = "";
      $found  = false;
      $i      = $StartWithIndex;
      while (!$found && $i < $this->NodeCount()) {
         if ($this->Nodes[$i]->GetLinkedModule() == $LinkedModul) {
            if (strpos($this->Nodes[$i]->GetCallSign(), $Repeater) !== false) {
               $suffix = $this->Nodes[$i]->GetSuffix();
               $found = true;
            }
         }
         $i++;
      }
      return $suffix;
   }
   
   public function GetCallsignAndSuffixByID($RandomId) {
      $suffix   = "";
      $callsign = "";
      $i        = 0;
      while ($i < $this->NodeCount()) {
         if ($this->Nodes[$i]->GetRandomID() == $RandomId) {
            if (trim($this->Nodes[$i]->GetSuffix()) == "") {
               return $this->Nodes[$i]->GetCallSign();
            }
            else {
               return $this->Nodes[$i]->GetCallSign().'-'.$this->Nodes[$i]->GetSuffix();
            }
         }
         $i++;
      }
      return 'N/A';
   }
   
   public function StationCount() {
      return count($this->Stations);
   }
   
   public function GetStation($ArrayIndex) {
      if (isset($this->Stations[$ArrayIndex])) {
         return $this->Stations[$ArrayIndex];
      }
      return false;
   }
   
   public function GetFlag($Callsign) {
      $Image     = "";
      $Letters = 4;
      $Name = "";
      while ($Letters >= 2) {
         $Prefix = substr(trim($Callsign), 0, $Letters);
               if (isset($this->Flagarray_DXCC[$Prefix])) {
                  $Image = $this->Flagarray[ $this->Flagarray_DXCC[$Prefix] ]['ISO'];
                  $Name  = $this->Flagarray[ $this->Flagarray_DXCC[$Prefix] ]['Country'];
                  break;
               }
         $Letters--;
      }
      return array(strtolower($Image), $Name);
   }
   
   public function GetModules() {
      $out = array();
      for ($i=0;$i<$this->NodeCount();$i++) {
          $Found = false;
          $b = 0;
          while ($b < count($out) && !$Found) {
             if ($out[$b] == $this->Nodes[$i]->GetLinkedModule()) {
                $Found = true;
             }
             $b++;
          }
          if (!$Found && (trim($this->Nodes[$i]->GetLinkedModule()) != "")) {
             $out[] = $this->Nodes[$i]->GetLinkedModule();
          }
      }
      return $out;
   }
      
   public function GetModuleOfNode($Node) {
      die("FUNCTION DEPRECATED...");
      $Node = trim(str_replace("   ", "-", $Node));
      $Node = trim(str_replace("  ", "-", $Node));
      $Node = trim(str_replace(" ", "-", $Node));
      $found  = false;
      $i      = 0;
      $Module = "";
      while (!$found && $i<$this->NodeCount()) {
         if (strpos($Node, $this->Nodes[$i]->GetFullCallsign()) !== false) { 
            $Module = $this->Nodes[$i]->GetLinkedModule(); 
            $found = true;
         }
         
         $i++;
      }
      return $Module;
   }  
   
   public function GetCallSignsInModules($Module) {
      $out = array();
      for ($i=0;$i<$this->NodeCount();$i++) {
          if ($this->Nodes[$i]->GetLinkedModule() == $Module) {
             $out[] = $this->Nodes[$i]->GetCallsign();
          }  
      }
      return $out;
   }
   
   public function GetNodesInModulesById($Module) {
      $out = array();
      for ($i=0;$i<$this->NodeCount();$i++) {
          if ($this->Nodes[$i]->GetLinkedModule() == $Module) {
             $out[] = $this->Nodes[$i]->GetRandomID();
          }  
      }
      return $out;
   }
   
   public function SetCallingHome($CallingHomeVariables, $Hash) {
      
      if (!isset($CallingHomeVariables['Active']))                {    $CallingHomeVariables['Active']            = false; }
      if (!isset($CallingHomeVariables['MyDashBoardURL']))        {    $CallingHomeVariables['MyDashBoardURL']    = '';    }
      if (!isset($CallingHomeVariables['ServerURL']))             {    $CallingHomeVariables['ServerURL']         = '';    }
      if (!isset($CallingHomeVariables['Country']))               {    $CallingHomeVariables['Country']           = '';    }
      if (!isset($CallingHomeVariables['Comment']))               {    $CallingHomeVariables['Comment']           = '';    }
      if (!isset($CallingHomeVariables['OverrideIPAddress']))     {    $CallingHomeVariables['OverrideIPAddress'] = false; }
      if (!isset($CallingHomeVariables['InterlinkFile']))         {    $CallingHomeVariables['InterlinkFile']     = '';    }
      
      // Validate URLs
      if (!empty($CallingHomeVariables['MyDashBoardURL'])) {
         if (filter_var($CallingHomeVariables['MyDashBoardURL'], FILTER_VALIDATE_URL) === false) {
               $CallingHomeVariables['MyDashBoardURL'] = '';
         }
      }
      if (!empty($CallingHomeVariables['ServerURL'])) {
         if (filter_var($CallingHomeVariables['ServerURL'], FILTER_VALIDATE_URL) === false) {
               $CallingHomeVariables['ServerURL'] = '';
         }
      }

      if (!file_exists($CallingHomeVariables['InterlinkFile']))   {    
         $this->Interlinkfile      = '';    
         $this->Transferinterlink  = false;
      }
      else {
         $this->Transferinterlink  = true;
         $this->Interlinkfile      = $CallingHomeVariables['InterlinkFile'];
      }
      
      $this->CallingHomeActive          = ($CallingHomeVariables['Active'] === true);
      $this->CallingHomeHash            = $Hash;
      $this->CallingHomeDashboardURL    = $CallingHomeVariables['MyDashBoardURL'];
      $this->CallingHomeServerURL       = $CallingHomeVariables['ServerURL'];
      $this->CallingHomeCountry         = $CallingHomeVariables['Country'];
      $this->CallingHomeComment         = $CallingHomeVariables['Comment'];
      $this->CallingHomeOverrideIP      = $CallingHomeVariables['OverrideIPAddress'];
      
   }
      
   public function PushCallingHome() {
      $CallingHome = @fopen($this->CallingHomeServerURL."?ReflectorName=".$this->ReflectorName."&ReflectorUptime=".$this->ServiceUptime."&ReflectorHash=".$this->CallingHomeHash."&DashboardURL=".$this->CallingHomeDashboardURL."&Country=".urlencode($this->CallingHomeCountry)."&Comment=".urlencode($this->CallingHomeComment)."&OverrideIP=".$this->CallingHomeOverrideIP, "r");
   }   
   
   public function ReadInterlinkFile() {
    if (empty($this->Interlinkfile)) {
        return false;
    }
    
    // Prevent path traversal, the file can live anywhere but must be xlxd.interlink
    $realPath = realpath($this->Interlinkfile);
    if ($realPath === false || !is_file($realPath) || basename($realPath) !== 'xlxd.interlink') {
        error_log("ReadInterlinkFile blocked - invalid path");
        return false;
    }
    
    if (file_exists($realPath) && is_readable($realPath)) {
        $this->Interlinks = array();
        $this->InterlinkXML = "";
        $Interlinkfilecontent = file($realPath);
        for ($i=0;$i<count($Interlinkfilecontent);$i++) {
            if (trim($Interlinkfilecontent[$i]) !== '' && substr($Interlinkfilecontent[$i], 0, 1) != '#') {
                $Interlink = explode(" ", $Interlinkfilecontent[$i]);
                $this->Interlinks[] = new Interlink();
                if (isset($Interlink[0])) { 
                    $this->Interlinks[count($this->Interlinks)-1]->SetName(trim($Interlink[0])); 
                }
                if (isset($Interlink[1])) { 
                    $this->Interlinks[count($this->Interlinks)-1]->SetAddress(trim($Interlink[1])); 
                }
                if (isset($Interlink[2])) { 
                    $Modules = str_split(trim($Interlink[2]), 1);
                    for ($j=0;$j<count($Modules);$j++) {
                        $this->Interlinks[count($this->Interlinks)-1]->AddModule($Modules[$j]);
                    }
                }
            }
        }
        return true;
    }
    return false;
   }
   
   public function PrepareInterlinkXML() {
    $xml = '
<interlinks>';
    for ($i=0;$i<count($this->Interlinks);$i++) {
        $xml .= '
   <interlink>
      <name>'.htmlspecialchars($this->Interlinks[$i]->GetName(), ENT_XML1, 'UTF-8').'</name>
      <address>'.htmlspecialchars($this->Interlinks[$i]->GetAddress(), ENT_XML1, 'UTF-8').'</address>
      <modules>'.htmlspecialchars($this->Interlinks[$i]->GetModules(), ENT_XML1, 'UTF-8').'</modules>
   </interlink>';
    }
    $xml .= '
</interlinks>';
    $this->InterlinkXML = $xml;
   }
   
   public function PrepareReflectorXML() {
    $this->ReflectorXML = '
<reflector>
   <name>'.htmlspecialchars($this->ReflectorName, ENT_XML1, 'UTF-8').'</name>
   <uptime>'.intval($this->ServiceUptime).'</uptime>
   <hash>'.htmlspecialchars($this->CallingHomeHash, ENT_XML1, 'UTF-8').'</hash>
   <url>'.htmlspecialchars($this->CallingHomeDashboardURL, ENT_XML1, 'UTF-8').'</url>
   <country>'.htmlspecialchars($this->CallingHomeCountry, ENT_XML1, 'UTF-8').'</country>
   <comment>'.htmlspecialchars($this->CallingHomeComment, ENT_XML1, 'UTF-8').'</comment>
   <ip>'.htmlspecialchars($this->CallingHomeOverrideIP, ENT_XML1, 'UTF-8').'</ip>
   <reflectorversion>'.htmlspecialchars($this->Version, ENT_XML1, 'UTF-8').'</reflectorversion>
</reflector>';
   }
      
   public function CallHome() {
    // Validate ServerURL is not localhost/internal IP
    $parsed = parse_url($this->CallingHomeServerURL);
    if (!isset($parsed['host'])) {
        error_log("CallHome failed - invalid URL");
        return false;
    }
    
    $ip = gethostbyname($parsed['host']);
    if (filter_var($ip, FILTER_VALIDATE_IP, FILTER_FLAG_NO_PRIV_RANGE | FILTER_FLAG_NO_RES_RANGE) === false) {
        error_log("CallHome blocked - internal/private IP detected");
        return false;
    }
    
    // Sanitize all data being sent
    $xml = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<query>CallingHome</query>'.$this->ReflectorXML.$this->InterlinkXML;
    
    $p = @stream_context_create(array('http' => array(
        'header'  => "Content-type: application/x-www-form-urlencoded\r\n",
        'method'  => 'POST', 
        'content' => http_build_query(array('xml' => $xml)),
        'timeout' => 10
    )));
    
    $result = @file_get_contents($this->CallingHomeServerURL, false, $p);
    if ($result === false) {
        error_log("CallHome connection failed");
        return false;
    }
    return true;
   }
         
   public function InterlinkCount() {
      return count($this->Interlinks);
   }

   public function GetInterlink($Index) {
      if (isset($this->Interlinks[$Index])) {
         return $this->Interlinks[$Index];
      }
      return false;
   }

   public function IsInterlinked($Reflectorname) {
      $i = -1;
      $f = false;
      while (!$f && $i < $this->InterlinkCount()) {
         $i++;
         if (isset($this->Interlinks[$i])) {
               if ($this->Interlinks[$i]->GetName() == $Reflectorname) {
                  $f = true;
                  return $i;
               }
         }
      }
      return -1;
   }
}
?>
