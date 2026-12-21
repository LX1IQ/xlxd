<?php
// Copyright (c) 2026 Luc Engelmann (LX1IQ)
// Maintenance and further development of XLX.

if (!isset($_SESSION['FilterCallSign'])) {
    $_SESSION['FilterCallSign'] = null;
}

if (!isset($_SESSION['FilterModule'])) {
    $_SESSION['FilterModule'] = null;
}

if (isset($_POST['do'])) {
    // Validate CSRF token
    if (!isset($_POST['csrf_token']) || !ValidateCSRFToken($_POST['csrf_token'])) {
        die('CSRF token validation failed');
    }

    if ($_POST['do'] == 'SetFilter') {

        if (isset($_POST['txtSetCallsignFilter'])) {
            $_POST['txtSetCallsignFilter'] = trim($_POST['txtSetCallsignFilter']);
            if ($_POST['txtSetCallsignFilter'] == "") {
                $_SESSION['FilterCallSign'] = null;
            }
            else {
                // Validate callsign format (alphanumeric, dash, asterisk only)
                if (preg_match('/^[A-Z0-9\-\*]+$/i', $_POST['txtSetCallsignFilter'])) {
                    $_SESSION['FilterCallSign'] = $_POST['txtSetCallsignFilter'];
                    if (strpos($_SESSION['FilterCallSign'], "*") === false) {
                        $_SESSION['FilterCallSign'] = "*".$_SESSION['FilterCallSign']."*";
                    }
                } else {
                    // Invalid format, reject it
                    $_SESSION['FilterCallSign'] = null;
                }
            }
        }

        if (isset($_POST['txtSetModuleFilter'])) {
            $_POST['txtSetModuleFilter'] = trim($_POST['txtSetModuleFilter']);
            if ($_POST['txtSetModuleFilter'] == "") {
                $_SESSION['FilterModule'] = null;
            }
            else {
                // Validate module is single letter A-Z
                if (preg_match('/^[A-Z]$/i', $_POST['txtSetModuleFilter'])) {
                    $_SESSION['FilterModule'] = strtoupper($_POST['txtSetModuleFilter']);
                } else {
                    // Invalid format, reject it
                    $_SESSION['FilterModule'] = null;
                }
            }
        }
    }
}

if (isset($_GET['do'])) {
    if ($_GET['do'] == "resetfilter") {
        $_SESSION['FilterModule'] = null;
        $_SESSION['FilterCallSign'] = null;
    }
}

?>

<div class="row">
   <div class="col-md-9">
      <table class="table table-striped table-hover">
<?php
if ($PageOptions['UserPage']['ShowFilter']) {
  echo '
 <tr>
   <th colspan="8">
      <table width="100%" border="0">
         <tr>
            <td align="left">
               <form name="frmFilterCallSign" method="post" action="./index.php">
                  <input type="hidden" name="do" value="SetFilter" />
                  <input type="hidden" name="csrf_token" value="' . GenerateCSRFToken() . '" />
                  <input type="text" class="FilterField" value="'.SafeOutputAttr($_SESSION['FilterCallSign']).'" name="txtSetCallsignFilter" placeholder="Callsign" />
                  <input type="submit" value="Apply" class="FilterSubmit" />
               </form>
            </td>';
              if (($_SESSION['FilterModule'] != null) || ($_SESSION['FilterCallSign'] != null)) {
                  echo '
         <td><a href="./index.php?do=resetfilter" class="smalllink">Disable filters</a></td>';
              }
              echo '            
            <td align="right" style="padding-right:3px;">
               <form name="frmFilterModule" method="post" action="./index.php">
                  <input type="hidden" name="do" value="SetFilter" />
                  <input type="hidden" name="csrf_token" value="' . GenerateCSRFToken() . '" />
                  <input type="text" class="FilterField" value="'.SafeOutputAttr($_SESSION['FilterModule']).'" name="txtSetModuleFilter" placeholder="Module" />
                  <input type="submit" value="Apply" class="FilterSubmit" />
               </form>
            </td>
      </table>
   </th>
</tr>';
}
?>
         <tr class="table-center">   
            <th class="col-md-1">#</th>
            <th class="col-md-1">Flag</th>
            <th class="col-md-2">Callsign</th>
            <th class="col-md-2">Suffix</th>
            <th class="col-md-1">DPRS</th>
            <th class="col-md-2">Via / Peer</th>
            <th class="col-md-2">Last heard</th>
            <th class="col-md-1"><img src="./img/ear.png" alt="Listening on" /></th>
         </tr>
<?php

$Reflector->LoadFlags();
$eventNow = time();
$position = -1;
for ($i=0;$i<$Reflector->StationCount();$i++) {
    if (DashboardCallsignHidden($Reflector->Stations[$i]->GetCallsignOnly())) continue;
    ++$position;
    $ShowThisStation = true;
    if ($PageOptions['UserPage']['ShowFilter']) {
        $CS = true;
        if ($_SESSION['FilterCallSign'] != null) {
            if (!fnmatch($_SESSION['FilterCallSign'], $Reflector->Stations[$i]->GetCallSign(), FNM_CASEFOLD)) {
                $CS = false;
            }
        }
        $MO = true;
        if ($_SESSION['FilterModule'] != null) {
            if (trim(strtolower($_SESSION['FilterModule'])) != strtolower($Reflector->Stations[$i]->GetModule())) {
                $MO = false;
            }
        }

        $ShowThisStation = ($CS && $MO);
    }

    if ($ShowThisStation) {
        $heard = $Reflector->Stations[$i]->GetLastHeardTime();

        echo '
      <tr class="table-center">
       <td>';
        if ($i == 0 && is_int($heard) && $heard <= $eventNow && $heard > $eventNow - 60) {
            echo '<img src="./img/tx.gif" style="margin-top:3px;" height="20"/>';
        } else {
            echo($position + 1);
        }


        echo '</td>
        <td>';

        list ($Flag, $Name) = $Reflector->GetFlag($Reflector->Stations[$i]->GetCallSign());
        if (file_exists("./img/flags/" . $Flag . ".png")) {
            echo '<a href="#" class="tip"><img src="./img/flags/' . $Flag . '.png" class="table-flag" alt="' . $Name . '"><span>' . $Name . '</span></a>';
        }
        echo '</td>
   <td><a href="https://www.qrz.com/db/' . SafeOutput($Reflector->Stations[$i]->GetCallsignOnly()) . '" class="pl" target="_blank">' . SafeOutput($Reflector->Stations[$i]->GetCallsignOnly()) . '</a></td>
   <td>' . SafeOutput($Reflector->Stations[$i]->GetSuffix()) . '</td>
   <td><a href="http://www.aprs.fi/' . SafeOutput($Reflector->Stations[$i]->GetCallsignOnly()) . '" class="pl" target="_blank"><img src="./img/sat.png" alt=""></a></td>
   <td>' . SafeOutput(DashboardCallsignHidden($Reflector->Stations[$i]->GetVia()) ? '—' : $Reflector->Stations[$i]->GetVia());
        if ($Reflector->Stations[$i]->GetPeer() != $Reflector->GetReflectorName()) {
            echo ' / ' . SafeOutput($Reflector->Stations[$i]->GetPeer());
        }
        echo '</td>
   ' . LastHeardCell($heard, $eventNow) . '
   <td>' . SafeOutput($Reflector->Stations[$i]->GetModule()) . '</td>
 </tr>';
    }
    if ($position == $PageOptions['LastHeardPage']['LimitTo']) break;
}

?> 
 
      </table>
   </div>
   <div class="col-md-3">
      <table class="table table-striped table-hover">
         <?php 

$Modules = $Reflector->GetModules();
$EchoModule = $Reflector->GetEchoModule();
if ($EchoModule !== null && !in_array($EchoModule, $Modules, true)) {
   $Modules[] = $EchoModule;
}
if (!empty($PageOptions['HideEmptyModules'])) {
   $Modules = array_values(array_intersect($Modules, array_keys($ModuleUsers)));
   $AlwaysVisibleModules = $PageOptions['AlwaysVisibleModules'] ?? array();
   if (is_array($AlwaysVisibleModules)) {
      // The XML reports occupied modules and Parrot, not the enabled module count.
      $ModuleCount = isset($PageOptions['NumberOfModules']) ? min(max((int)$PageOptions['NumberOfModules'], 0), 26) : 26;
      foreach ($AlwaysVisibleModules as $module) {
         if (!is_string($module)) continue;
         $module = strtoupper(trim($module));
         if (!preg_match('/^[A-Z]$/D', $module)) continue;
         if ($module !== $EchoModule && ord($module) - ord('A') >= $ModuleCount) continue;
         if (!in_array($module, $Modules, true)) $Modules[] = $module;
      }
   }
}
sort($Modules, SORT_STRING);
echo '<tr>';
for ($i=0;$i<count($Modules);$i++) {
   
   $module = $Modules[$i];
   echo '<th>';
   if (isset($PageOptions['ModuleNames'][$module])) {
      $name = $PageOptions['ModuleNames'][$module];
      echo $name;
      if (trim($name) != '') echo '<br />';
   }
   echo $module.$Reflector->GetEchoIndicator($module).'</th>';
}

echo '</tr><tr>';

$GlobalPositions = array();

for ($i=0;$i<count($Modules);$i++) {
    
   $Users = $ModuleUsers[$Modules[$i]] ?? array();
   echo '<td><table class="table table-hover">';

   $UserCheckedArray = array();
   
   for ($j=0;$j<count($Users);$j++) {
       $Displayname = $Reflector->GetCallsignAndSuffixByID($Users[$j]);
      echo '
            <tr>
               <td><a href="http://www.aprs.fi/' . SafeOutput($Displayname) . '" class="pl" target="_blank">' . SafeOutput($Displayname) . '</a> </td>
            </tr>';
      $UserCheckedArray[] = $Users[$j];
   }
   echo '</table></td>';
}

echo '</tr>';

?>
      </table>
   </div>
</div>